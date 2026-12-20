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
static unsigned hm_script_constants(const uint8_t *b, size_t size, arcturus_engine_constant *out, unsigned max);

/* The stage cache hashes the sequence of constants. NSDictionary has no
 * stable iteration order across launches, whereas the AIR indices are fixed. */
static int hm_constant_order(const void *a, const void *b)
{
	const arcturus_engine_constant *x = a, *y = b;
	return (x->index > y->index) - (x->index < y->index);
}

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
- (NSString *)arcturusBaseName;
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
- (NSString *)arcturusBaseName { return [(id<MTLFunction>)_original name]; }
- (NSData *)bitcodeData
{
	return ((NSData *(*)(id, SEL))objc_msgSend)(_original, _cmd);
}
@end

#ifdef HM_A618_PROFILE
/* The opt-in hardware check records the window server, SpringBoard, Setup
 * and icon renderer pipeline inputs. Omit library bytes and bound output. */
static void hm_profile_stage(unsigned job, const char *stage, id f, const arcturus_engine_constant *values, unsigned n)
{
	if (!f) return;
	NSString *base = [f isKindOfClass:[ArcturusSpecializedFunction class]] ? [f arcturusBaseName] : [f name];
	NSMutableString *s = [NSMutableString string];
	for (unsigned i = 0; i < n; ++i) {
		[s appendFormat:@" %u=%llx", values[i].index, (unsigned long long)values[i].bits];
		for (unsigned j = 0; j < 3; ++j) if (values[i].more[j])
			[s appendFormat:@"+%u=%llx", j + 1, (unsigned long long)values[i].more[j]];
	}
	hm_print("link %u %s %s (%s) %u%s\n", job, stage, base.UTF8String, [[f name] UTF8String], n, s.UTF8String);
}
#endif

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
	SEL scriptSel = sel_getUid("newConstantScriptForFunction:name:specializedName:errorMessage:");
	NSDictionary *declarations = f.functionConstantsDictionary;
	arcturus_engine_constant entries[64] = { 0 };
	unsigned count = 0;
	id fn = nil;
	if (![f respondsToSelector:sel_getUid("bitcodeData")]) goto done;
	/* Use Metal's own local serialization when available. The script can
	 * contain values omitted by functionConstantsDictionary. A diagnostic
	 * or an unrecognized record must go back to the framework. */
	if ([values respondsToSelector:scriptSel]) {
		id message = nil;
		dispatch_data_t script = ((dispatch_data_t (*)(id, SEL, id, id, id, id *))objc_msgSend)(
		    values, scriptSel, f, desc.name, desc.specializedName, &message);
		if (script) {
			const void *bytes = NULL;
			size_t size = 0;
			dispatch_data_t map = dispatch_data_create_map(script, &bytes, &size);
			if (map) {
				count = hm_script_constants(bytes, size, entries, 64);
				dispatch_release(map);
			}
			dispatch_release(script);
			if (!count || message) goto done;
			HM_ONCE("local AIRC: %s, %u values from %lu declarations\n", desc.name.UTF8String,
			    count, (unsigned long)declarations.count);
		} else if (message) goto done;
	}
	if (!count && [values respondsToSelector:valueSel] && declarations.count && declarations.count <= 64) {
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
	}
	if (count) {
		qsort(entries, count, sizeof(*entries), hm_constant_order);
		for (unsigned i = 1; i < count; i++)
			if (entries[i - 1].index == entries[i].index) goto done;
		NSData *data = [NSData dataWithBytes:entries length:count * sizeof(*entries)];
		fn = [[ArcturusSpecializedFunction alloc] initWithFunction:f descriptor:desc constants:data];
		HM_ONCE("local AIR specialization: %s as %s with %u constants\n", desc.name.UTF8String,
		    desc.specializedName.UTF8String ?: "(original)", count);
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
