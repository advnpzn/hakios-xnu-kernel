; SPDX-License-Identifier: MIT
; A alias case that must stay straight-line.
source_filename = "tri_four_alias_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

define float @sample(float %x, ptr addrspace(1) %p) {
  %square = fmul float %x, %x
  %f = fadd float %square, 1.0
  ret float %f
}

define <4 x float> @tri_four_alias_fs(ptr addrspace(1) %c) {
  %p = getelementptr float, ptr addrspace(1) %c, i64 1
  %a = call float @sample(float 2.0, ptr addrspace(1) %c)
  %b = call float @sample(float 3.0, ptr addrspace(1) %p)
  %d = call float @sample(float 4.0, ptr addrspace(1) %c)
  %e = call float @sample(float 5.0, ptr addrspace(1) %c)
  %r0 = insertelement <4 x float> undef, float %a, i32 0
  %r1 = insertelement <4 x float> %r0, float %b, i32 1
  %r2 = insertelement <4 x float> %r1, float %d, i32 2
  %r3 = insertelement <4 x float> %r2, float %e, i32 3
  ret <4 x float> %r3
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_four_alias_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6}
!6 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"c"}
