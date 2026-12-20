; SPDX-License-Identifier: MIT
; Hand-written AIR. Two uses of the same helpers can select different
; branches. A flag travels through both helpers as a one-word struct.
source_filename = "linked_flags_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

%Flags = type { i32 }
@flags.MTL_FC_INIT_0_u = internal addrspace(2) externally_initialized constant <4 x i32> undef, section "air.fc_initializer", align 16
@mode = internal addrspace(2) global i32 undef, align 4
@table = internal addrspace(2) global i8 0, align 1

define internal void @init() section "air.static_init" {
  %flags = load <4 x i32>, ptr addrspace(2) @flags.MTL_FC_INIT_0_u, align 16
  %word = extractelement <4 x i32> %flags, i32 1
  store i32 %word, ptr addrspace(2) @mode, align 4
  %upper = extractelement <4 x i32> %flags, i32 2
  %bit = lshr i32 %upper, 16
  %byte = trunc i32 %bit to i8
  %present = and i8 %byte, 1
  store i8 %present, ptr addrspace(2) @table, align 1
  ret void
}

declare <4 x float> @custom_fn.MTL_VISIBLE_FN_REF(<2 x float>, <4 x float>) section "air.externally_defined"

define internal <4 x float> @shade(%Flags %flags, ptr addrspace(2) %colour, <2 x float> %xy) {
  %base = load <4 x float>, ptr addrspace(2) %colour, align 16
  %mode = extractvalue %Flags %flags, 0
  %mask = and i32 %mode, 1073741824
  %plain = icmp eq i32 %mask, 0
  br i1 %plain, label %simple, label %linked
simple:
  ret <4 x float> %base
linked:
  %result = call <4 x float> @custom_fn.MTL_VISIBLE_FN_REF(<2 x float> %xy, <4 x float> %base)
  ret <4 x float> %result
}

define internal <4 x float> @apply(%Flags %flags, ptr addrspace(2) %colour, <2 x float> %xy) {
  %result = call <4 x float> @shade(%Flags %flags, ptr addrspace(2) %colour, <2 x float> %xy)
  ret <4 x float> %result
}

define <4 x float> @linked_flags_fs(<4 x float> %pos, ptr addrspace(2) %colour, ptr addrspace(1) %functions) {
  %xy = shufflevector <4 x float> %pos, <4 x float> undef, <2 x i32> <i32 0, i32 1>
  %mode = load i32, ptr addrspace(2) @mode, align 4
  %flags = insertvalue %Flags undef, i32 %mode, 0
  %a = call <4 x float> @apply(%Flags zeroinitializer, ptr addrspace(2) %colour, <2 x float> %xy)
  %b = call <4 x float> @apply(%Flags %flags, ptr addrspace(2) %colour, <2 x float> %xy)
  %sum = fadd <4 x float> %a, %b
  ret <4 x float> %sum
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.visible_function_references = !{!7}
!air.function_constants = !{!8}
!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @linked_flags_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6, !9, !10}
!10 = !{i32 2, !"air.function_constant", !11, !"air.visible_function_table", !"air.location_index", i32 8, i32 1, !"air.read", !"air.arg_type_name", !"visible_function_table", !"air.arg_name", !"functions"}
!11 = !{ptr addrspace(2) @table, !"bool", !"has_table"}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!7 = !{!"air.visible_function_reference", ptr @custom_fn.MTL_VISIBLE_FN_REF, !"custom_fn"}
!8 = !{ptr addrspace(2) @flags.MTL_FC_INIT_0_u, !"uint4", !"flags", i32 0, i1 true}
!9 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"colour"}
