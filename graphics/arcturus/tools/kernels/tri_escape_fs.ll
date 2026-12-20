; Hand-written AIR fixture, MIT. Both integer globals have a single
; initializer store. An aggregate in a third global takes their addresses.
; The second expression keeps the address of the render target selector.
source_filename = "tri_escape_fs"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-ios16.5.0"

@other = internal addrspace(2) global i32 undef, align 4
@slot = internal addrspace(2) global i32 undef, align 4
@aliases = internal addrspace(2) global [2 x i64] [i64 ptrtoint (ptr addrspace(2) @other to i64), i64 ptrtoint (ptr addrspace(2) @slot to i64)], align 8

define internal void @choose_target() section "air.static_init" {
  store i32 0, ptr addrspace(2) @other, align 4
  store i32 1, ptr addrspace(2) @slot, align 4
  ret void
}

define <4 x float> @tri_escape_fs() {
  ret <4 x float> <float 1.0, float 0.0, float 0.5, float 1.0>
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}

!0 = !{i32 2, i32 5, i32 0}
!1 = !{!"Metal", i32 3, i32 0, i32 0}
!2 = !{ptr @tri_escape_fs, !3, !5}
!3 = !{!4}
!4 = !{!"air.render_target", ptr addrspace(2) @slot, i32 0, !"air.arg_type_name", !"float4"}
!5 = !{}
