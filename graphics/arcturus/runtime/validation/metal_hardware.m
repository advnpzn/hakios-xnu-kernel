/* Opt-in, one-shot test on a real Gram. Link the OS frameworks only. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>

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
            const uint8_t *bytes = copy.contents;
            for (NSUInteger i = 0; i < n; ++i) {
                CHECK(bytes[i] == 0x7c && ((uint8_t *)p)[i] == (i < n / 2 ? 0x7c : 0x93));
            }
        }
        CHECK(freed == 1 && !munmap(p, n));
        [copy release];
        LOG("shared import, blit and release passed\n");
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
    [queue release];
    CHECK(!check_variants(device));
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
