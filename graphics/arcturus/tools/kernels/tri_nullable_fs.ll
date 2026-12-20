; SPDX-License-Identifier: MIT
; Pass a nullable device pointer through two helpers. The inner helper
; reads only on the non-null path. Both the offset and its predicate
; must be local SSA values in each function before NIR inlining.
source_filename = "tri_nullable_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

define internal <4 x float> @read_if_present(ptr addrspace(1) %p) {
  %null = icmp eq ptr addrspace(1) %p, null
  br i1 %null, label %outside, label %inside
outside:
  ret <4 x float> zeroinitializer
inside:
  %colour = load <4 x float>, ptr addrspace(1) %p, align 16
  ret <4 x float> %colour
}

define internal <4 x float> @forward(ptr addrspace(1) %p) {
  %colour = call <4 x float> @read_if_present(ptr addrspace(1) %p)
  ret <4 x float> %colour
}

define <4 x float> @tri_nullable_fs(<4 x float> %pos, ptr addrspace(1) %buffer) {
entry:
  %x = extractelement <4 x float> %pos, i32 0
  %left = fcmp olt float %x, 16.0
  br i1 %left, label %valid, label %join
valid:
  %addr = getelementptr <4 x float>, ptr addrspace(1) %buffer, i32 1
  br label %join
join:
  %p = phi ptr addrspace(1) [ %addr, %valid ], [ null, %entry ]
  %result = call <4 x float> @forward(ptr addrspace(1) %p)
  ret <4 x float> %result
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_nullable_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6, !7}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!7 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 32, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"buffer"}
