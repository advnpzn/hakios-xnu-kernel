/* Exercise our _MTLDevice subclass with an in-process command interpreter.
 * Never call MTLAddDevice and never publish a service to any other process. */
#include <sys/mman.h>
#include "arcturus-engine/arcturus_engine.h"
#define arcturus_engine_open arcturus_engine_open_fake
#include "ArcturusEngineCA.m"
#undef arcturus_engine_open

#define MSG(...) dprintf(2, "metal-model: " __VA_ARGS__)
#define REQUIRE(x) do { if (!(x)) { MSG("failed %s at line %d\n", #x, __LINE__); return 1; } } while (0)
static int test_metal(void)
{
    char board[64] = "";
    size_t len = sizeof(board);
    REQUIRE(!sysctlbyname("hw.board.name", board, &len, NULL, 0) && !strcmp(board, "qemu-virt"));
    MSG("QEMU, A618 packet interpreter only\n");
    id<MTLDevice> dev = (id)[[ArcturusDevice alloc] initWithAcceleratorPort:0];
    REQUIRE(dev && [dev conformsToProtocol:@protocol(MTLDevice)]);
    MSG("device %s\n", [[dev name] UTF8String]);
    /* Perform the Metal framework setup that normally follows registration with MTLAddDevice.
     * Never install the test object in its device list. */
    const char *setup[] = { "initLimits", "initGPUFamilySupport", "initFeatureQueries" };
    for (size_t i = 0; i < sizeof(setup) / sizeof(setup[0]); i++) {
        SEL sel = sel_registerName(setup[i]);
        REQUIRE([dev respondsToSelector:sel]);
        ((void (*)(id, SEL))objc_msgSend)(dev, sel);
    }
    uint64_t mem = 0;
    len = sizeof(mem);
    REQUIRE(!sysctlbyname("hw.memsize", &mem, &len, NULL, 0) && mem);
    ArcturusDevice *driver = (id)dev;
    REQUIRE([dev hasUnifiedMemory] && [driver sharedMemorySize] == mem && [driver dedicatedMemorySize] == 0);
    REQUIRE([dev maxBufferLength] == (256ul << 20) && ![driver supportsTileShaders]);
    NSUInteger before = [dev currentAllocatedSize];
    id<MTLBuffer> temp = [dev newBufferWithLength:4ul << 20 options:MTLResourceStorageModeShared];
    REQUIRE(temp && [temp contents] && [temp length] == (4ul << 20));
    NSUInteger allocated = [dev currentAllocatedSize];
    REQUIRE(allocated >= before + (4ul << 20));
    [(id)temp release];
    MSG("shared %llu, dedicated 0, active bytes %lu -> %lu -> %lu\n", mem, before, allocated, [dev currentAllocatedSize]);
    REQUIRE([dev currentAllocatedSize] == before);
    id<MTLCommandQueue> queue = [dev newCommandQueue];
    REQUIRE(queue);
    MSG("queue ready\n");
    @autoreleasepool {
        const NSUInteger n = 32768;
        void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        REQUIRE(p != MAP_FAILED);
        __block int freed = 0;
        void (^releaseBytes)(void *, NSUInteger) = ^(void *at, NSUInteger size) {
            freed += at == p && size == n ? 1 : -100;
        };
        REQUIRE(![dev newBufferWithLength:[dev maxBufferLength] + 1 options:0]);
        REQUIRE(![dev newBufferWithBytesNoCopy:p length:32 options:0 deallocator:releaseBytes]);
        REQUIRE(![dev newBufferWithBytesNoCopy:p length:n options:MTLResourceStorageModePrivate deallocator:releaseBytes]);
        REQUIRE(!freed);
        id<MTLBuffer> user = [dev newBufferWithBytesNoCopy:p length:n options:0 deallocator:releaseBytes];
        REQUIRE(user && [user contents] == p && [user cpuCacheMode] == MTLCPUCacheModeDefaultCache && [user gpuAddress]);
        REQUIRE([dev currentAllocatedSize] >= before + n);
        id<MTLBuffer> copy = [dev newBufferWithLength:n options:0];
        REQUIRE(copy);
        @autoreleasepool {
            id<MTLCommandBuffer> cmd = [queue commandBuffer];
            id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
            REQUIRE(blit);
            [blit copyFromBuffer:user sourceOffset:0 toBuffer:copy destinationOffset:0 size:n];
            [blit fillBuffer:user range:NSMakeRange(n / 2, n / 2) value:0x93];
            [blit endEncoding];
            memset(p, 0x7c, n);
            [(id)user release];
            REQUIRE(!freed);
            [cmd commit]; [cmd waitUntilCompleted];
            REQUIRE(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
            for (NSUInteger i = 0; i < n; ++i) {
                REQUIRE(((uint8_t *)[copy contents])[i] == 0x7c);
                REQUIRE(((uint8_t *)p)[i] == (i < n / 2 ? 0x7c : 0x93));
            }
        }
        REQUIRE(freed == 1);
        [(id)copy release];
        REQUIRE(!munmap(p, n));
        MSG("no-copy pointer, writes in both directions, release and bounds passed\n");
    }

    @autoreleasepool {
        id<MTLBuffer> a = [dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
        id<MTLBuffer> b = [dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
        REQUIRE(a && b && [a contents] && [b contents]);
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
        REQUIRE(cmd && blit);
        [blit fillBuffer:a range:NSMakeRange(16, 1024) value:0x5a];
        [blit copyFromBuffer:a sourceOffset:16 toBuffer:b destinationOffset:32 size:1024];
        [blit endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        REQUIRE(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
        uint8_t *bytes = [b contents];
        for (size_t i = 0; i < 65536; ++i) REQUIRE(bytes[i] == (i >= 32 && i < 1056 ? 0x5a : 0));
        [(id)a release]; [(id)b release];
        MSG("fill and copy passed\n");
    }
    @autoreleasepool {
        MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:32 height:16 mipmapped:NO];
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [dev newTextureWithDescriptor:desc];
        REQUIRE(tex);
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = tex;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(1,0,1,1);
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:pass];
        REQUIRE(enc);
        [enc endEncoding];
        [cmd commit]; [cmd waitUntilCompleted];
        REQUIRE(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
        uint32_t words[32*16] = { 0 };
        [tex getBytes:words bytesPerRow:32*4 fromRegion:MTLRegionMake2D(0, 0, 32, 16) mipmapLevel:0];
        for (size_t i = 0; i < 32*16; ++i) REQUIRE(words[i] == 0xffff00ff);
        [(id)tex release];
        MSG("clear and readback passed\n");
    }
    @autoreleasepool {
        NSError *error = nil;
        NSURL *url = [NSURL fileURLWithPath:@"/System/Library/Frameworks/QuartzCore.framework/default.metallib"];
        id<MTLLibrary> lib = [dev newLibraryWithURL:url error:&error];
        if (!lib) MSG("library error %s\n", [[error description] UTF8String]);
        REQUIRE(lib);
        MSG("Metal library contains %lu functions\n", (unsigned long)[[lib functionNames] count]);
        id<MTLFunction> kernel = [lib newFunctionWithName:@"compute_average_luma"];
        REQUIRE(kernel);
        id<MTLComputePipelineState> compute = [dev newComputePipelineStateWithFunction:kernel error:&error];
        if (!compute) MSG("compute error %s\n", [[error description] UTF8String]);
        REQUIRE(compute);
        MSG("compute pipeline created\n");
        MTLRenderPipelineDescriptor *pipe = [[MTLRenderPipelineDescriptor alloc] init];
        pipe.vertexFunction = [[lib newFunctionWithName:@"upsample_vert_lpf"] autorelease];
        pipe.fragmentFunction = [[lib newFunctionWithName:@"upsample_frag_lpf"] autorelease];
        REQUIRE(pipe.vertexFunction && pipe.fragmentFunction);
        MTLVertexDescriptor *layout = [MTLVertexDescriptor vertexDescriptor];
        for (MTLVertexAttribute *attr in pipe.vertexFunction.vertexAttributes) {
            NSUInteger i = attr.attributeIndex;
            MSG("attribute %lu (%s) type %lu\n", i, attr.name.UTF8String, (NSUInteger)attr.attributeType);
            REQUIRE(i == 0 || i == 1 || i == 3);
            REQUIRE(attr.attributeType == (i == 1 ? MTLDataTypeFloat2 : MTLDataTypeFloat4));
            layout.attributes[i].format = i == 1 ? MTLVertexFormatFloat2 : MTLVertexFormatFloat4;
            layout.attributes[i].offset = i == 0 ? 0 : i == 1 ? 16 : 24;
            layout.attributes[i].bufferIndex = 0;
        }
        layout.layouts[0].stride = 40;
        layout.layouts[0].stepFunction = MTLVertexStepFunctionPerVertex;
        pipe.vertexDescriptor = layout;
        pipe.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        id<MTLRenderPipelineState> render = [dev newRenderPipelineStateWithDescriptor:pipe error:&error];
        if (!render) MSG("render error %s\n", [[error description] UTF8String]);
        REQUIRE(render);
        MSG("render pipeline created\n");
        /* Supply actual bindings for the two QuartzCore pipelines. Only packet state is
         * checked here. There is no model for the instructions executed by an A618 shader core. */
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                      width:32 height:32 mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        td.storageMode = MTLStorageModeShared;
        id<MTLTexture> source = [dev newTextureWithDescriptor:td];
        id<MTLTexture> target = [dev newTextureWithDescriptor:td];
        id<MTLBuffer> dest = [dev newBufferWithLength:16384 options:0];
        REQUIRE(source && target && dest);
        uint32_t pixels[32*32] = {0};
        [source replaceRegion:MTLRegionMake2D(0, 0, 32, 32) mipmapLevel:0 withBytes:pixels bytesPerRow:32 * 4];
        struct {
            uint16_t origin[2], bounds[2];
            uint32_t iterations, groups;
            uint8_t step, level, pad[2];
        } luma = {{0, 0}, {32, 32}, 1, 1, 1, 0, {0, 0}};
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLComputeCommandEncoder> encoder = [cmd computeCommandEncoder];
        REQUIRE(encoder);
        [encoder setComputePipelineState:compute];
        [encoder setTexture:source atIndex:0];
        [encoder setBytes:&luma length:sizeof(luma) atIndex:0];
        [encoder setBuffer:dest offset:0 atIndex:2];
        [encoder setThreadgroupMemoryLength:1024 atIndex:0];
        [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [encoder endEncoding]; [cmd commit]; [cmd waitUntilCompleted];
        if (cmd.error) MSG("dispatch error %s\n", [cmd.error.localizedDescription UTF8String]);
        REQUIRE(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
        uint32_t draws, dispatches, faults;
        REQUIRE(arcturus_engine_fake_counts([driver hakiosDevice], &draws, &dispatches, &faults));
        MSG("dispatches %u, faults %u\n", dispatches, faults);
        REQUIRE(dispatches && !faults);
        const float mvp[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        const float transform[4] = {1,1,0,0}, axis[2] = {1.0/32,0}, scale = 1;
        MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
        id<MTLSamplerState> sampler = [dev newSamplerStateWithDescriptor:sd];
        [sd release];
        REQUIRE(sampler);
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = target;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        cmd = [queue commandBuffer];
        id<MTLRenderCommandEncoder> draw = [cmd renderCommandEncoderWithDescriptor:pass];
        REQUIRE(draw);
        [draw setRenderPipelineState:render];
        const float vertices[][10] = {
            {-1,-1,0,1, 0,0, 1,0,0,1}, {1,-1,0,1, 1,0, 0,1,0,1}, {0,1,0,1, 0.5f,1, 0,0,1,1}
        };
        [draw setVertexBytes:vertices length:sizeof(vertices) atIndex:0];
        [draw setVertexBytes:mvp length:sizeof(mvp) atIndex:2];
        [draw setVertexBytes:transform length:sizeof(transform) atIndex:3];
        [draw setVertexBytes:axis length:sizeof(axis) atIndex:5];
        [draw setFragmentBytes:&scale length:sizeof(scale) atIndex:6];
        [draw setFragmentTexture:source atIndex:3];
        [draw setFragmentSamplerState:sampler atIndex:0];
        [draw drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [draw endEncoding]; [cmd commit]; [cmd waitUntilCompleted];
        if (cmd.error) MSG("draw error %s\n", [cmd.error.localizedDescription UTF8String]);
        REQUIRE(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
        REQUIRE(arcturus_engine_fake_counts([driver hakiosDevice], &draws, &dispatches, &faults));
        MSG("draws %u, dispatches %u, faults %u\n", draws, dispatches, faults);
        REQUIRE(draws && dispatches && !faults);
        [(id)sampler release]; [(id)source release]; [(id)target release]; [(id)dest release];
        [(id)render release]; [pipe release]; [(id)compute release]; [(id)kernel release]; [(id)lib release];
    }
    [(id)queue release]; [(id)dev release];
    return 0;
}
int main(void)
{
    int rc;
    @autoreleasepool { rc = test_metal(); }
    if (rc == 0) MSG("PASS (packet model only)\n");
    return rc;
}
