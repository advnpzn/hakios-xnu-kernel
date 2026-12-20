/* Opt-in, one-shot test on a real Gram. Link the OS frameworks only. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "../../validation/fixtures/fill_id_bc.hpp"
#include "imageblock_fill_bc.hpp"
#include "../../validation/fixtures/tri_pos_vs_bc.hpp"
#include "../../validation/fixtures/tri_color_fs_bc.hpp"

using namespace arcturus::engine::kernels;

#define LOG(...) dprintf(2, "metal-hardware: " __VA_ARGS__)
#define CHECK(expr) do { if (!(expr)) { LOG("failed line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

@protocol GramMemory <MTLDevice>
- (uint64_t)sharedMemorySize;
- (uint64_t)dedicatedMemorySize;
@end

@protocol GramLibrary <MTLLibrary>
- (id)newLocalFunction:(MTLFunctionDescriptor *)descriptor;
@end

@protocol GramVariant <MTLFunction>
- (NSData *)arcturusConstants;
@end

@protocol GramPass <MTLCommandBuffer>
- (void)gramSetTiled:(BOOL)tiled;
- (NSInteger)gramTileCount;
@end

/* The hand-written shaders under tools/kernels are already AIR. Expose
 * the same bitcodeData input that Arcturus reads from a library function.
 * Compilation, encoding, submission and completion stay in the OS plug-in. */
@interface GramAIR : NSObject <MTLFunction, NSCopying>
@property (nonatomic, readonly) NSData *bitcodeData;
@end

@implementation GramAIR
@synthesize name = _name, functionType = _type, device = _device, label = _label;
+ (id)function:(NSString *)name type:(MTLFunctionType)type device:(id<MTLDevice>)device
         bytes:(const uint8_t *)bytes length:(NSUInteger)length
{
    GramAIR *f = [[[self alloc] init] autorelease];
    f->_device = [device retain];
    f->_name = [name copy];
    f->_type = type;
    f->_bitcodeData = [[NSData alloc] initWithBytes:bytes length:length];
    return f;
}
- (void)dealloc
{
    [_name release]; [_label release]; [_device release]; [_bitcodeData release];
    [super dealloc];
}
- (id)copyWithZone:(NSZone *)zone { return [self retain]; }
- (MTLPatchType)patchType { return MTLPatchTypeNone; }
- (NSInteger)patchControlPointCount { return -1; }
- (MTLFunctionOptions)options { return MTLFunctionOptionNone; }
- (NSArray *)vertexAttributes { return nil; }
- (NSArray *)stageInputAttributes { return nil; }
- (NSDictionary *)functionConstantsDictionary { return @{}; }
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)index { return nil; }
// MTLFunction still requires this selector in the 16.5 SDK.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)index
                                               reflection:(MTLAutoreleasedArgument *)reflection
{
    if (reflection) *reflection = nil;
    return nil;
}
#pragma clang diagnostic pop
@end

static int finish(id<MTLCommandBuffer> cmd)
{
    [cmd commit];
    [cmd waitUntilCompleted];
    if (cmd.error) LOG("command failed: %s\n", cmd.error.localizedDescription.UTF8String);
    CHECK(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
    return 0;
}

static int check_compute(id<MTLDevice> device, id<MTLCommandQueue> queue)
{
    LOG("dispatching fill_id\n");
    id<MTLFunction> kernel = [GramAIR function:@"fill_id" type:MTLFunctionTypeKernel device:device
        bytes:fill_id_bc length:sizeof(fill_id_bc)];
    NSError *error = nil;
    id<MTLComputePipelineState> state = [device newComputePipelineStateWithFunction:kernel error:&error];
    if (!state) LOG("compute pipeline: %s\n", error.localizedDescription.UTF8String);
    CHECK(state);
    const uint32_t count = 1024, add = 0x512ac9d7;
    id<MTLBuffer> output = [device newBufferWithLength:(count + 1) * 4 options:MTLResourceStorageModeShared];
    CHECK(output.contents);
    memset(output.contents, 0xa5, output.length);
    id<MTLCommandBuffer> cmd = queue.commandBuffer;
    id<MTLComputeCommandEncoder> enc = cmd.computeCommandEncoder;
    CHECK(enc);
    [enc setComputePipelineState:state];
    [enc setBuffer:output offset:0 atIndex:0];
    [enc setBytes:&add length:sizeof(add) atIndex:1];
    [enc dispatchThreadgroups:MTLSizeMake(count / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [enc endEncoding];
    CHECK(!finish(cmd));
    const uint32_t *words = (const uint32_t *)output.contents;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t expected = i * 0x9e3779b1u + add;
        if (words[i] != expected) {
            LOG("fill_id at %u got %#x expected %#x\n", i, words[i], expected);
            return 1;
        }
    }
    CHECK(words[count] == 0xa5a5a5a5);
    [output release];
    [state release];
    LOG("compute fill_id readback 1024/1024 passed\n");
    return 0;
}

/* The compiler turns this specific full-group fill into independent stores.
 * Exercise the ordinary compute encoder, with no tile pass or scratch memory. */
static int check_imageblock_fill(id<MTLDevice> device, id<MTLCommandQueue> queue)
{
    LOG("dispatching explicit imageblock fill\n");
    id<MTLFunction> kernel = [GramAIR function:@"orange" type:MTLFunctionTypeKernel device:device
        bytes:imageblock_fill_bc length:sizeof(imageblock_fill_bc)];
    NSError *error = nil;
    id<MTLComputePipelineState> state = [device newComputePipelineStateWithFunction:kernel error:&error];
    if (!state) LOG("imageblock fill pipeline: %s\n", error.localizedDescription.UTF8String);
    CHECK(state && state.maxTotalThreadsPerThreadgroup >= 64 && !state.staticThreadgroupMemoryLength);

    // Leave a guard to the right and below the grid. All values are exact half floats.
    const unsigned w = 96, h = 40, gridW = 64, gridH = 32;
    const uint16_t orange[4] = {0x3c00, 0x3800, 0, 0x3c00};   // 1, 0.5, 0, 1
    const uint16_t guard = 0x3400;                             // 0.25
    uint16_t pixels[h][w][4];
    for (auto &row : pixels) for (auto &pixel : row) for (auto &v : pixel) v = guard;
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
        width:w height:h mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    id<MTLTexture> target = [device newTextureWithDescriptor:desc];
    CHECK(target);
    MTLRegion region = MTLRegionMake2D(0, 0, w, h);
    [target replaceRegion:region mipmapLevel:0 withBytes:pixels bytesPerRow:sizeof(pixels[0])];
    id<MTLCommandBuffer> cmd = queue.commandBuffer;
    id<MTLComputeCommandEncoder> enc = cmd.computeCommandEncoder;
    CHECK(enc);
    [enc setComputePipelineState:state];
    [enc setTexture:target atIndex:2];
    [enc dispatchThreadgroups:MTLSizeMake(gridW / 16, gridH / 4, 1) threadsPerThreadgroup:MTLSizeMake(16, 4, 1)];
    [enc endEncoding];
    CHECK(!finish(cmd));
    memset(pixels, 0xa5, sizeof(pixels));
    [target getBytes:pixels bytesPerRow:sizeof(pixels[0]) fromRegion:region mipmapLevel:0];
    for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
        for (unsigned c = 0; c < 4; ++c) {
            const uint16_t expected = x < gridW && y < gridH ? orange[c] : guard;
            if (pixels[y][x][c] != expected) {
                LOG("imageblock fill at (%u,%u) channel %u got %#x expected %#x\n", x, y, c, pixels[y][x][c], expected);
                return 1;
            }
        }
    }
    [target release];
    [state release];
    LOG("explicit imageblock fill readback %u/%u and %u guard pixels passed\n",
        gridW * gridH, gridW * gridH, w * h - gridW * gridH);
    return 0;
}

/* At 32 x 1008 there is room for both attachments, but the A618 bin height
 * limit requires splitting the pass. Depth stays in the tiles. Verify it
 * via occlusion and repeat without depth writes to check the overlap. */
static int draw_pair(id<MTLDevice> device, id<MTLCommandQueue> queue, id<MTLRenderPipelineState> state,
                     BOOL tiled, BOOL writeDepth)
{
    const unsigned w = 32, h = 1008;
    const char *mode = tiled ? "GMEM" : "sysmem";
    LOG("%s indirect + indexed indirect, depth write %d\n", mode, writeDepth);
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
        width:w height:h mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> color = [device newTextureWithDescriptor:desc];
    desc.pixelFormat = MTLPixelFormatDepth32Float;
    desc.storageMode = MTLStorageModePrivate;
    desc.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> depth = [device newTextureWithDescriptor:desc];
    MTLDepthStencilDescriptor *ds = [[MTLDepthStencilDescriptor alloc] init];
    ds.depthCompareFunction = MTLCompareFunctionLess;
    ds.depthWriteEnabled = writeDepth;
    id<MTLDepthStencilState> test = [device newDepthStencilStateWithDescriptor:ds];
    [ds release];
    CHECK(depth && color && test);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = color;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.depthAttachment.texture = depth;
    pass.depthAttachment.loadAction = MTLLoadActionClear;
    pass.depthAttachment.clearDepth = 1;
    pass.depthAttachment.storeAction = MTLStoreActionDontCare;

    // Near red left half, then a far green indexed quad covering both halves.
    const float red[][8] = {
        {-1,-1,.25,1, 1,0,0,1}, {0,-1,.25,1, 1,0,0,1}, {-1, 1,.25,1, 1,0,0,1},
        {-1, 1,.25,1, 1,0,0,1}, {0,-1,.25,1, 1,0,0,1}, { 0, 1,.25,1, 1,0,0,1}
    };
    const float green[][8] = {
        {-1,-1,.75,1, 0,1,0,1}, {1,-1,.75,1, 0,1,0,1},
        {-1, 1,.75,1, 0,1,0,1}, {1, 1,.75,1, 0,1,0,1}
    };
    const uint16_t idx[] = {0,1,2, 2,1,3};
    struct Args {
        MTLDrawPrimitivesIndirectArguments first;
        MTLDrawIndexedPrimitivesIndirectArguments second;
    };
    const Args args = {{6, 1, 0, 0}, {6, 1, 0, 0, 0}};
    id<MTLBuffer> indices = [device newBufferWithBytes:idx length:sizeof(idx) options:MTLResourceStorageModeShared];
    id<MTLBuffer> source = [device newBufferWithBytes:&args length:sizeof(args) options:MTLResourceStorageModeShared];
    id<MTLBuffer> indirect = [device newBufferWithLength:sizeof(args) options:MTLResourceStorageModeShared];
    CHECK(indices && source && indirect.contents);
    memset(indirect.contents, 0, sizeof(args));
    id<GramPass> cmd = (id)queue.commandBuffer;
    CHECK([cmd respondsToSelector:@selector(gramSetTiled:)] && [cmd respondsToSelector:@selector(gramTileCount)]);
    [cmd gramSetTiled:tiled];
    // Only the preceding GPU copy can provide nonzero counts to these draws.
    id<MTLBlitCommandEncoder> copy = cmd.blitCommandEncoder;
    CHECK(copy);
    [copy copyFromBuffer:source sourceOffset:0 toBuffer:indirect destinationOffset:0 size:sizeof(args)];
    [copy endEncoding];
    id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:pass];
    CHECK(enc);
    [enc setRenderPipelineState:state];
    [enc setDepthStencilState:test];
    [enc setVertexBytes:red length:sizeof(red) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle indirectBuffer:indirect indirectBufferOffset:0];
    [enc setVertexBytes:green length:sizeof(green) atIndex:0];
    [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt16 indexBuffer:indices indexBufferOffset:0
        indirectBuffer:indirect indirectBufferOffset:offsetof(Args, second)];
    [enc endEncoding];
    CHECK(!finish(cmd));
    NSInteger tiles = [cmd gramTileCount];
    LOG("%s recorded %ld tiles\n", mode, (long)tiles);
    CHECK(tiled ? tiles >= 2 : tiles == 0);
    CHECK(!memcmp(indirect.contents, &args, sizeof(args)));
    NSMutableData *data = [NSMutableData dataWithLength:w * h * 4];
    CHECK(data.mutableBytes);
    [color getBytes:data.mutableBytes bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
    const uint32_t *pixels = (const uint32_t *)data.bytes;
    for (unsigned i = 0; i < w * h; i++) {
        const uint32_t expected = writeDepth && i % w < w / 2 ? 0xff0000ffu : 0xff00ff00u;
        if (pixels[i] != expected) {
            LOG("%s at (%u,%u) got %#x expected %#x\n", mode, i % w, i / w, pixels[i], expected);
            return 1;
        }
    }
    [indirect release]; [source release]; [indices release];
    [test release]; [depth release]; [color release];
    LOG("%s color readback %u/%u passed, depth write %d\n", mode, w * h, w * h, writeDepth);
    return 0;
}

static MTLRenderPipelineDescriptor *new_color_pipeline(id<MTLDevice> device)
{
    MTLRenderPipelineDescriptor *pipe = [[MTLRenderPipelineDescriptor alloc] init];
    pipe.vertexFunction = [GramAIR function:@"tri_pos_vs" type:MTLFunctionTypeVertex device:device
        bytes:tri_pos_vs_bc length:sizeof(tri_pos_vs_bc)];
    pipe.fragmentFunction = [GramAIR function:@"tri_color_fs" type:MTLFunctionTypeFragment device:device
        bytes:tri_color_fs_bc length:sizeof(tri_color_fs_bc)];
    MTLVertexDescriptor *layout = [MTLVertexDescriptor vertexDescriptor];
    for (NSUInteger i = 0; i < 2; i++) {
        layout.attributes[i].format = MTLVertexFormatFloat4;
        layout.attributes[i].offset = i * 16;
        layout.attributes[i].bufferIndex = 0;
    }
    layout.layouts[0].stride = 32;
    layout.layouts[0].stepFunction = MTLVertexStepFunctionPerVertex;
    pipe.vertexDescriptor = layout;
    return pipe;
}

static int check_render(id<MTLDevice> device, id<MTLCommandQueue> queue)
{
    MTLRenderPipelineDescriptor *pipe = new_color_pipeline(device);
    pipe.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    pipe.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    NSError *error = nil;
    id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:pipe error:&error];
    [pipe release];
    if (!state) LOG("render pipeline: %s\n", error.localizedDescription.UTF8String);
    CHECK(state);
    CHECK(!draw_pair(device, queue, state, NO, YES));
    LOG("indirect and indexed indirect readback passed\n");
    CHECK(!draw_pair(device, queue, state, YES, YES));
    CHECK(!draw_pair(device, queue, state, YES, NO));
    LOG("tiled GMEM color and depth occlusion passed\n");
    [state release];
    return 0;
}

/* SpringBoard requests a 396x396 memoryless BGRA8 target and a resolve.
 * A four-sample pass can resolve 1/4 and 3/4 coverage, unlike two samples. */
static int check_msaa(id<MTLDevice> device, id<MTLCommandQueue> queue)
{
    LOG("drawing BGRA8 4x MSAA with resolve\n");
    CHECK([device supportsTextureSampleCount:1] && [device supportsTextureSampleCount:2] &&
          [device supportsTextureSampleCount:4] && ![device supportsTextureSampleCount:8]);
    MTLRenderPipelineDescriptor *pipe = new_color_pipeline(device);
    pipe.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    pipe.rasterSampleCount = 4;
    NSError *error = nil;
    id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:pipe error:&error];
    [pipe release];
    if (!state) LOG("MSAA pipeline: %s\n", error.localizedDescription.UTF8String);
    CHECK(state);
    const unsigned side = 396, left = side / 4, right = 3 * side / 4;
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:side height:side mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> resolved = [device newTextureWithDescriptor:desc];
    desc.textureType = MTLTextureType2DMultisample;
    desc.sampleCount = 4;
    desc.storageMode = MTLStorageModeMemoryless;
    desc.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> color = [device newTextureWithDescriptor:desc];
    CHECK(color.sampleCount == 4 && resolved.sampleCount == 1);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = color;
    pass.colorAttachments[0].resolveTexture = resolved;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
    pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;

    // Adreno's default four x positions are 1/8, 3/8, 5/8, 7/8 of the pixel.
    const float l = 2 * (left + .75f) / side - 1, r = 2 * (right + .75f) / side - 1;
    const float red[][8] = {
        {l,-1,.5,1, 1,0,0,1}, {r,-1,.5,1, 1,0,0,1}, {l,1,.5,1, 1,0,0,1},
        {l, 1,.5,1, 1,0,0,1}, {r,-1,.5,1, 1,0,0,1}, {r,1,.5,1, 1,0,0,1}
    };
    id<MTLCommandBuffer> cmd = queue.commandBuffer;
    id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:pass];
    CHECK(enc);
    [enc setRenderPipelineState:state];
    [enc setVertexBytes:red length:sizeof(red) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    [enc endEncoding];
    CHECK(!finish(cmd));
    NSMutableData *data = [NSMutableData dataWithLength:side * side * 4];
    CHECK(data.mutableBytes);
    [resolved getBytes:data.mutableBytes bytesPerRow:side * 4 fromRegion:MTLRegionMake2D(0, 0, side, side) mipmapLevel:0];
    const uint8_t *pixels = (const uint8_t *)data.bytes;
    for (unsigned i = 0; i < side * side; ++i) {
        const uint8_t *p = pixels + i * 4;
        const unsigned x = i % side;
        const unsigned n = x == left ? 1 : x == right ? 3 : (x > left && x < right) ? 4 : 0;
        // Allow either rounding direction for the two fractional columns only.
        if (p[1] || p[3] != 255 || p[2] < n * 255 / 4 || p[2] > (n * 255 + 3) / 4 ||
            p[0] < (4 - n) * 255 / 4 || p[0] > ((4 - n) * 255 + 3) / 4) {
            LOG("MSAA at (%u,%u) got BGRA %u,%u,%u,%u expected %u/4 red\n", x, i / side, p[0], p[1], p[2], p[3], n);
            return 1;
        }
    }
    [color release]; [resolved release]; [state release];
    LOG("BGRA8 4x MSAA resolve passed, %u pixels including %u partial pixels\n", side * side, 2 * side);
    return 0;
}

static int check_variants(id<MTLDevice> device)
{
    NSURL *url = [NSURL fileURLWithPath:@"/System/Library/Frameworks/QuartzCore.framework/default.metallib"];
    NSError *error = nil;
    id<GramLibrary> lib = (id)[device newLibraryWithURL:url error:&error];
    CHECK(lib && [lib respondsToSelector:@selector(newLocalFunction:)]);
    MTLFunctionDescriptor *desc = [MTLFunctionDescriptor functionDescriptor];
    desc.name = @"fixed_frag_lph_cpf";
    id<MTLFunction> base = [lib newFunctionWithName:desc.name];
    NSDictionary *declared = base.functionConstantsDictionary;
    LOG("QuartzCore has %lu functions, %s has %lu constants\n",
        lib.functionNames.count, desc.name.UTF8String, declared.count);
    CHECK(base && declared.count && declared.count <= 64);
    id<GramVariant> variants[3] = { nil, nil, nil };
    for (unsigned i = 0; i < 3; ++i) {
        MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
        uint64_t words[4] = { i & 1, 0, 0, 0 };
        NSArray *keys = declared.allValues;
        if (i == 2) keys = keys.reverseObjectEnumerator.allObjects;
        for (MTLFunctionConstant *c in keys)
            [values setConstantValue:words type:c.type atIndex:c.index];
        desc.specializedName = [NSString stringWithFormat:@"Variant%u", i];
        desc.constantValues = values;
        [values release];
        variants[i] = [lib newLocalFunction:desc];
        CHECK(variants[i] && [variants[i] arcturusConstants].length && [variants[i].name isEqual:desc.specializedName]);
    }
    CHECK(![[variants[0] arcturusConstants] isEqual:[variants[1] arcturusConstants]]);
    CHECK([[variants[0] arcturusConstants] isEqual:[variants[2] arcturusConstants]]);
    [variants[2] release];
    [variants[0] release];
    [variants[1] release];
    [base release];
    [lib release];
    LOG("independent QuartzCore variants and stable constant ordering passed\n");
    return 0;
}

static int run(void)
{
    char board[64] = "";
    size_t size = sizeof(board);
    CHECK(!sysctlbyname("hw.board.name", board, &size, NULL, 0) && !strcmp(board, "gram"));
    uint64_t mem = 0;
    size = sizeof(mem);
    CHECK(!sysctlbyname("hw.memsize", &mem, &size, NULL, 0) && mem);
    LOG("asking Metal for the system device\n");
    id<GramMemory> device = (id)MTLCreateSystemDefaultDevice();
    CHECK(device && [device.name hasPrefix:@"Adreno 618 "] &&
          [device.name containsString:@"chip 0x6010800"] && [device isKindOfClass:NSClassFromString(@"ArcturusDevice")]);
    LOG("%s\n", device.name.UTF8String);
    CHECK(device.hasUnifiedMemory && [device sharedMemorySize] == mem && ![device dedicatedMemorySize]);
    NSUInteger before = device.currentAllocatedSize;
    const NSUInteger capacity = 4ul << 20;
    id<MTLBuffer> block = [device newBufferWithLength:capacity options:MTLResourceStorageModeShared];
    CHECK(block && block.contents && block.length == capacity);
    NSUInteger used = device.currentAllocatedSize;
    CHECK(used >= before + capacity);
    [block release];
    LOG("shared %llu B, dedicated 0, max buffer %lu, allocated %lu -> %lu -> %lu\n",
        mem, device.maxBufferLength, before, used, device.currentAllocatedSize);
    CHECK(device.currentAllocatedSize == before);

    id<MTLCommandQueue> queue = [device newCommandQueue];
    CHECK(queue);
    @autoreleasepool {
        const NSUInteger n = 32768;
        void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        CHECK(p != MAP_FAILED);
        __block int freed = 0;
        id<MTLBuffer> imported = [device newBufferWithBytesNoCopy:p length:n options:MTLResourceStorageModeShared
            deallocator:^(void *addr, NSUInteger length) { freed += addr == p && length == n ? 1 : -100; }];
        CHECK(imported && imported.contents == p && imported.gpuAddress);
        id<MTLBuffer> copy = [device newBufferWithLength:n options:MTLResourceStorageModeShared];
        CHECK(copy && copy.contents);
        @autoreleasepool {
            id<MTLCommandBuffer> cmd = queue.commandBuffer;
            id<MTLBlitCommandEncoder> blit = cmd.blitCommandEncoder;
            CHECK(blit);
            [blit copyFromBuffer:imported sourceOffset:0 toBuffer:copy destinationOffset:0 size:n];
            [blit fillBuffer:imported range:NSMakeRange(n / 2, n / 2) value:0x93];
            [blit endEncoding];
            memset(p, 0x7c, n);
            [imported release];
            CHECK(!freed);
            [cmd commit];
            [cmd waitUntilCompleted];
            CHECK(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
            const uint8_t *bytes = (const uint8_t *)copy.contents;
            for (NSUInteger i = 0; i < n; ++i) {
                CHECK(bytes[i] == 0x7c && ((uint8_t *)p)[i] == (i < n / 2 ? 0x7c : 0x93));
            }
        }
        CHECK(freed == 1 && !munmap(p, n));
        [copy release];
        LOG("shared import, blit and release passed\n");
    }
    @autoreleasepool {
        // A compositor can receive read-only pages. Keep the CPU protection
        // in place through the GPU read and release of the final reference.
        const NSUInteger n = 32768;
        uint8_t *p = (uint8_t *)mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        CHECK(p != MAP_FAILED);
        for (NSUInteger i = 0; i < n; ++i) p[i] = (uint8_t)(i ^ (i >> 8) ^ 0x65);
        CHECK(!mprotect(p, n, PROT_READ));
        __block int freed = 0;
        id<MTLBuffer> source = [device newBufferWithBytesNoCopy:p length:n options:MTLResourceStorageModeShared
            deallocator:^(void *addr, NSUInteger length) { freed += addr == p && length == n ? 1 : -100; }];
        CHECK(source && source.contents == p && source.gpuAddress);
        id<MTLBuffer> copy = [device newBufferWithLength:n options:MTLResourceStorageModeShared];
        CHECK(copy && copy.contents);
        @autoreleasepool {
            id<MTLCommandBuffer> cmd = queue.commandBuffer;
            id<MTLBlitCommandEncoder> blit = cmd.blitCommandEncoder;
            CHECK(blit);
            [blit copyFromBuffer:source sourceOffset:0 toBuffer:copy destinationOffset:0 size:n];
            [blit endEncoding];
            [source release];
            CHECK(!freed);
            [cmd commit];
            [cmd waitUntilCompleted];
            CHECK(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
            CHECK(!memcmp(p, copy.contents, n));
        }
        CHECK(freed == 1 && !munmap(p, n));
        [copy release];
        LOG("read-only shared import, blit and release passed\n");
    }

    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
        width:32 height:16 mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [device newTextureWithDescriptor:desc];
    CHECK(tex);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = tex;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(1, 0, 1, 1);
    id<MTLCommandBuffer> cmd = queue.commandBuffer;
    id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:pass];
    CHECK(enc);
    [enc endEncoding];
    [cmd commit];
    [cmd waitUntilCompleted];
    CHECK(cmd.status == MTLCommandBufferStatusCompleted && !cmd.error);
    uint32_t pixels[32 * 16] = { 0 };
    [tex getBytes:pixels bytesPerRow:128 fromRegion:MTLRegionMake2D(0, 0, 32, 16) mipmapLevel:0];
    for (size_t i = 0; i < 512; ++i) CHECK(pixels[i] == 0xffff00ff);
    LOG("render pass clear and readback 512/512 passed\n");
    [tex release];
    CHECK(!check_variants(device));
    CHECK(!check_compute(device, queue));
    CHECK(!check_render(device, queue));
    CHECK(!check_imageblock_fill(device, queue));
    CHECK(!check_msaa(device, queue));
    [queue release];
    [device release];
    return 0;
}

int main(void)
{
    alarm(25);
    @autoreleasepool {
        return run();
    }
}
