/*
 * Keep specialization local to the library supplied by this device. On
 * Darwin 27 the system library normally starts a separate compiler job for
 * every function descriptor. Arcturus consumes the original AIR and the
 * values directly when it links a pipeline. Neither library nor function
 * objects belonging to other devices are modified.
 *
 * Included by ArcturusEngineCA.m. Manual reference counting.
 */
static unsigned hm_data_type_bytes(MTLDataType type);
static void hm_constant_bits(arcturus_engine_constant *c, const void *value, unsigned bytes);

@interface _MTLDevice (ArcturusLibraries)
- (id)newLibraryWithURL:(NSURL *)url error:(NSError **)error;
- (id)newLibraryWithFile:(NSString *)path error:(NSError **)error;
- (id)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error;
- (id)newDefaultLibraryWithBundle:(NSBundle *)bundle error:(NSError **)error;
@end

@interface ArcturusLibraryObject : NSObject {
@protected
	id _original;
}
- (instancetype)initWithOriginal:(id)original;
@end

@implementation ArcturusLibraryObject
- (instancetype)initWithOriginal:(id)original
{
	if ((self = [super init])) _original = [original retain];
	return self;
}
- (void)dealloc { [_original release]; [super dealloc]; }
- (BOOL)respondsToSelector:(SEL)sel { return [super respondsToSelector:sel] || [_original respondsToSelector:sel]; }
- (BOOL)conformsToProtocol:(Protocol *)proto { return [super conformsToProtocol:proto] || [_original conformsToProtocol:proto]; }
- (id)forwardingTargetForSelector:(SEL)sel { return _original; }
- (id)device { return [_original device]; }
@end

/* A single base function can be requested with several sets of constant
 * values concurrently. Keep an immutable snapshot for each variant. */
@interface ArcturusSpecializedFunction : ArcturusLibraryObject <NSCopying> {
	NSData *_constants;
	NSString *_specializedName;
}
- (instancetype)initWithFunction:(id)function descriptor:(MTLFunctionDescriptor *)desc constants:(NSData *)constants;
- (NSData *)arcturusConstants;
@end

@implementation ArcturusSpecializedFunction
- (instancetype)initWithFunction:(id)function descriptor:(MTLFunctionDescriptor *)desc constants:(NSData *)constants
{
	if ((self = [super initWithOriginal:function])) {
		_constants = [constants copy];
		_specializedName = [desc.specializedName copy];
	}
	return self;
}
- (void)dealloc { [_specializedName release]; [_constants release]; [super dealloc]; }
- (id)copyWithZone:(NSZone *)zone { (void)zone; return [self retain]; }
- (NSString *)name { return _specializedName ?: [(id<MTLFunction>)_original name]; }
- (MTLFunctionType)functionType { return [(id<MTLFunction>)_original functionType]; }
- (NSData *)arcturusConstants { return _constants; }
- (NSData *)bitcodeData
{
	return ((NSData *(*)(id, SEL))objc_msgSend)(_original, _cmd);
}
@end

@interface ArcturusLibrary : ArcturusLibraryObject
@end

@implementation ArcturusLibrary
- (id)newLocalFunction:(MTLFunctionDescriptor *)desc
{
	if (!desc.name || !desc.constantValues || desc.options != MTLFunctionOptionNone) return nil;
	id<MTLFunction> f = [(id<MTLLibrary>)_original newFunctionWithName:desc.name];
	if (!f) return nil;
	id values = desc.constantValues;
	SEL valueSel = sel_getUid("constantValueWithFunctionConstant:");
	NSDictionary *declarations = f.functionConstantsDictionary;
	arcturus_engine_constant entries[64] = { 0 };
	unsigned count = 0;
	id fn = nil;
	if ([f respondsToSelector:sel_getUid("bitcodeData")] && [values respondsToSelector:valueSel] &&
	    declarations.count && declarations.count <= 64) {
		for (NSString *name in declarations) {
			MTLFunctionConstant *c = declarations[name];
			const void *value = ((const void *(*)(id, SEL, id))objc_msgSend)(values, valueSel, c);
			if (!value) {
				if (c.required) goto done;
				continue;
			}
			unsigned width = hm_data_type_bytes(c.type);
			if (!width || width > 32 || c.index > UINT32_MAX || count == 64) goto done;
			entries[count].index = (unsigned)c.index;
			hm_constant_bits(&entries[count++], value, width);
		}
		if (count) {
			NSData *data = [NSData dataWithBytes:entries length:count * sizeof(*entries)];
			fn = [[ArcturusSpecializedFunction alloc] initWithFunction:f descriptor:desc constants:data];
			HM_ONCE("local AIR specialization: %s with %u constants\n", desc.name.UTF8String, count);
		}
	}
done:
	if (!fn) {
		HM_ONCE("framework specialization: %s (%lu declarations, %u read, selector %d)\n",
		    desc.name.UTF8String, (unsigned long)declarations.count, count, [values respondsToSelector:valueSel]);
	}
	[f release];
	return fn;
}
- (id)newFunctionWithDescriptor:(MTLFunctionDescriptor *)desc error:(NSError **)error
{
	id fn = [self newLocalFunction:desc];
	return fn ?: [(id<MTLLibrary>)_original newFunctionWithDescriptor:desc error:error];
}
- (id)newFunctionWithDescriptor:(MTLFunctionDescriptor *)desc destinationArchive:(id)archive error:(NSError **)error
{
	id fn = archive ? nil : [self newLocalFunction:desc];
	return fn ?: ((id (*)(id, SEL, id, id, NSError **))objc_msgSend)(_original, _cmd, desc, archive, error);
}
- (id)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values error:(NSError **)error
{
	MTLFunctionDescriptor *desc = [MTLFunctionDescriptor functionDescriptor];
	desc.name = name;
	desc.constantValues = values;
	id fn = [self newLocalFunction:desc];
	return fn ?: [(id<MTLLibrary>)_original newFunctionWithName:name constantValues:values error:error];
}
@end

/* Each entry takes ownership of the +1 object from the superclass and
 * returns a +1 library. Its public methods can call through one another. */
static id
hm_owned_library(id library)
{
	if (!library || [library isKindOfClass:[ArcturusLibrary class]] ||
	    ![[library device] isKindOfClass:[ArcturusDevice class]]) return library;
	id result = [[ArcturusLibrary alloc] initWithOriginal:library];
	if (!result) return library;
	[library release];
	HM_ONCE("local AIR library ready\n");
	return result;
}
