; SPDX-License-Identifier: MIT
; Reserve a user sampler at 14. Two constexpr samplers then get 15 and 16.
; The last one uses repeat addressing, the first one clamps. The first is
; used only when both is set, leaving no compiler-owned slot to reuse.
source_filename = "tri_sampler_slots_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@__air_sampler_state.0 = internal addrspace(2) constant i64 34901797600493641, align 8
@__air_sampler_state.1 = internal addrspace(2) constant i64 34901797600493650, align 8
@both.MTL_FC_INIT_0_b = internal addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1

declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)

define <4 x float> @tri_sampler_slots_fs(<4 x float> %color, ptr addrspace(1) %t, ptr addrspace(2) %s) {
  %uv = shufflevector <4 x float> %color, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %r = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.1, <2 x float> %uv, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.0, float 0.0, i32 0)
  %v = extractvalue { <4 x float>, i8 } %r, 0
  %flag = load i8, ptr addrspace(2) @both.MTL_FC_INIT_0_b, align 1
  %both = trunc i8 %flag to i1
  br i1 %both, label %extra, label %single
single:
  ret <4 x float> %v
extra:
  %a = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state.0, <2 x float> %uv, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.0, float 0.0, i32 0)
  %b = extractvalue { <4 x float>, i8 } %a, 0
  %sum = fadd <4 x float> %v, %b
  ret <4 x float> %sum
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.sampler_states = !{!10, !11}
!air.function_constants = !{!9}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_sampler_slots_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6, !7, !8}
!6 = !{i32 0, !"air.fragment_input", !"generated(5colorDv4_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!7 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"t"}
!8 = !{i32 2, !"air.sampler", !"air.location_index", i32 14, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s"}
!9 = !{ptr addrspace(2) @both.MTL_FC_INIT_0_b, !"bool", !"both", i32 0, i1 true}
!10 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.0}
!11 = !{!"air.sampler_state", ptr addrspace(2) @__air_sampler_state.1}
