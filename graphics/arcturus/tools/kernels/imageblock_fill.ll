; SPDX-License-Identifier: MIT
; A hand-written positive case. Each lane paints its pixel orange and the
; first lane copies the group to texture 2. No device-specific names.
source_filename = "imageblock_fill"
target triple = "air64-apple-ios16.5.0"

%block = type { ptr addrspace(4) }
declare ptr addrspace(4) @air.imageblock_data(<2 x i16>, i32, i16)
declare void @air.wg.barrier(i32, i32, i32)
declare void @air.write_imageblock_slice_to_texture_2d.i16.v4f16(ptr addrspace(1), ptr addrspace(4), i1, <2 x i16>, <2 x i16>, <2 x i16>, i16, i1, i32)

define void @orange(%block %block_arg, ptr addrspace(1) %dest, <2 x i16> %lane, <2 x i16> %shape, <2 x i16> %group) {
paint:
  %p = call ptr addrspace(4) @air.imageblock_data(<2 x i16> %lane, i32 0, i16 0)
  store <4 x half> <half 0xH3C00, half 0xH3800, half 0xH0000, half 0xH3C00>, ptr addrspace(4) %p, align 8
  call void @air.wg.barrier(i32 8, i32 5, i32 1)
  %col = extractelement <2 x i16> %lane, i32 0
  %row = extractelement <2 x i16> %lane, i32 1
  %any = or i16 %col, %row
  %first = icmp eq i16 %any, 0
  br i1 %first, label %copy, label %finish
copy:
  %origin = mul <2 x i16> %group, %shape
  %start = call ptr addrspace(4) @air.imageblock_data(<2 x i16> zeroinitializer, i32 0, i16 0)
  call void @air.write_imageblock_slice_to_texture_2d.i16.v4f16(ptr addrspace(1) %dest, ptr addrspace(4) %start,
       i1 true, <2 x i16> zeroinitializer, <2 x i16> %shape, <2 x i16> %origin, i16 0, i1 false, i32 2)
  br label %finish
finish:
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @orange, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5, !6, !7}
!3 = !{i32 0, !"air.imageblock", !"explicit", !"air.imageblock_data_size", i32 8, !"air.struct_type_info", !8}
!4 = !{i32 1, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<half, write>"}
!5 = !{i32 2, !"air.thread_position_in_threadgroup", !"air.arg_type_name", !"ushort2"}
!6 = !{i32 3, !"air.threads_per_threadgroup", !"air.arg_type_name", !"ushort2"}
!7 = !{i32 4, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"ushort2"}
!8 = !{i32 0, i32 8, i32 0, !"half4", !"paint"}
