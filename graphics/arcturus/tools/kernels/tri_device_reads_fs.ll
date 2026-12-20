; SPDX-License-Identifier: MIT
; An identical read can be shared unless the second one is volatile.
source_filename = "tri_device_reads_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@special.MTL_FC_INIT_0_b = internal addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1

define <4 x float> @tri_device_reads_fs(ptr addrspace(1) %p) {
  %a = load <4 x float>, ptr addrspace(1) %p, align 16
  %x = extractelement <4 x float> %a, i32 0
  %neg = fcmp olt float %x, 0.0
  br i1 %neg, label %second, label %finish
finish:
  ret <4 x float> %a
second:
  %fc = load i8, ptr addrspace(2) @special.MTL_FC_INIT_0_b, align 1
  %flag = trunc i8 %fc to i1
  br i1 %flag, label %special, label %plain
special:
  %v = load volatile <4 x float>, ptr addrspace(1) %p, align 16
  br label %out
plain:
  %b = load <4 x float>, ptr addrspace(1) %p, align 16
  br label %out
out:
  %value = phi <4 x float> [ %b, %plain ], [ %v, %special ]
  %pair = fadd <4 x float> %a, %value
  ret <4 x float> %pair
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.function_constants = !{!7}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_device_reads_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6}
!6 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"p"}
!7 = !{ptr addrspace(2) @special.MTL_FC_INIT_0_b, !"bool", !"special", i32 0, i1 true}
