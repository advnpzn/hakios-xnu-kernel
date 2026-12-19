; Hand-written AIR, MIT. Same result as fill_id if both scratch vector
; round trips straddling the two aligned words preserve every other byte.
; Miscompiling even one lane makes the kernel write zero instead.
source_filename = "packed_vectors"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

define void @packed_vectors(ptr addrspace(1) %out, ptr addrspace(2) %c, i32 %gid) local_unnamed_addr {
  %cv = load i32, ptr addrspace(2) %c, align 4
  ; 0x9E3779B1 is odd, so gid -> gid*K is a bijection on 32-bit values: no two
  ; invocations can write the same word, which is what makes a readback of the
  ; buffer a check of WHICH invocation wrote each slot and not only that one did.
  %m = mul i32 %gid, -1640531535
  %v = add i32 %m, %cv
  %mem = alloca [8 x i8], align 4
  %next = getelementptr i8, ptr %mem, i64 4
  %two = getelementptr i8, ptr %mem, i64 2
  %three = getelementptr i8, ptr %mem, i64 3
  store i32 1144201745, ptr %mem, align 4
  store i32 -2005440939, ptr %next, align 4
  ; Little endian after the store, from low to high addresses
  ; 11 22 33 aa | bb cc dd 88
  store <4 x i8> <i8 -86, i8 -69, i8 -52, i8 -35>, ptr %three, align 1
  %lo = load i32, ptr %mem, align 4
  %hi = load i32, ptr %next, align 4
  %packed = load <4 x i8>, ptr %two, align 1
  %bytes = bitcast <4 x i8> %packed to i32
  %a = icmp eq i32 %lo, -1439489519
  %b = icmp eq i32 %hi, -1998730053
  %c1 = icmp eq i32 %bytes, -860116429
  ; 11 22 cc dd | ee ff dd 88
  store <2 x i16> <i16 -8756, i16 -18>, ptr %two, align 2
  %low = load i32, ptr %mem, align 4
  %high = load i32, ptr %next, align 4
  %pairs = load <2 x i16>, ptr %two, align 2
  %halves = bitcast <2 x i16> %pairs to i32
  %d = icmp eq i32 %low, -573824495
  %e = icmp eq i32 %high, -1998716946
  %f = icmp eq i32 %halves, -1122868
  %ab = and i1 %a, %b
  %cd = and i1 %c1, %d
  %ef = and i1 %e, %f
  %abcd = and i1 %ab, %cd
  %ok = and i1 %abcd, %ef
  %checked = select i1 %ok, i32 %v, i32 0
  %t = zext i32 %gid to i64
  %po = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %t
  store i32 %checked, ptr addrspace(1) %po, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @packed_vectors, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"c"}
!7 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}
