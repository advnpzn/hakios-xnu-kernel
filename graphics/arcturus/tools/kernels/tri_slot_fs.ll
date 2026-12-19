; Hand-written AIR fixture, MIT. The pipeline chooses the source and
; destination attachments independently. With fetching off, write teal
; even if the pipeline supplied a source outside the attachment table.
source_filename = "tri_slot_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@source.MTL_FC_INIT_0_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@fetch.MTL_FC_INIT_1_b = internal addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1
@sink.MTL_FC_INIT_2_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@slot = internal addrspace(2) global i32 undef, align 4
@enabled = internal addrspace(2) global i8 undef, align 1
@destination = internal addrspace(2) global i32 undef, align 4

define internal void @choose_attachments() section "air.static_init" {
  %src = load i32, ptr addrspace(2) @source.MTL_FC_INIT_0_i, align 4
  store i32 %src, ptr addrspace(2) @slot, align 4
  %read = load i8, ptr addrspace(2) @fetch.MTL_FC_INIT_1_b, align 1
  store i8 %read, ptr addrspace(2) @enabled, align 1
  %dst = load i32, ptr addrspace(2) @sink.MTL_FC_INIT_2_i, align 4
  store i32 %dst, ptr addrspace(2) @destination, align 4
  ret void
}

define <4 x float> @tri_slot_fs(<4 x float> %colour) local_unnamed_addr {
entry:
  %flag = load i8, ptr addrspace(2) @enabled, align 1
  %read = trunc i8 %flag to i1
  br i1 %read, label %fetch, label %out
fetch:
  %swapped = shufflevector <4 x float> %colour, <4 x float> undef, <4 x i32> <i32 2, i32 1, i32 0, i32 3>
  br label %out
out:
  %result = phi <4 x float> [ %swapped, %fetch ], [ <float 0.0, float 0.5, float 0.5, float 1.0>, %entry ]
  ret <4 x float> %result
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!air.function_constants = !{!8, !9, !10}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_slot_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", ptr addrspace(2) @destination, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{!6}
!6 = !{i32 0, !"air.function_constant", !7, !"air.render_target", ptr addrspace(2) @slot, !"air.arg_type_name", !"float4", !"air.arg_name", !"colour"}
!7 = !{ptr addrspace(2) @enabled, !"bool", !"enabled"}
!8 = !{ptr addrspace(2) @source.MTL_FC_INIT_0_i, !"int", !"source", i32 0, i1 true}
!9 = !{ptr addrspace(2) @fetch.MTL_FC_INIT_1_b, !"bool", !"fetch", i32 1, i1 true}
!10 = !{ptr addrspace(2) @sink.MTL_FC_INIT_2_i, !"int", !"sink", i32 2, i1 true}
