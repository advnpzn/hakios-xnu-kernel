; SPDX-License-Identifier: MIT
; Reference for imageblock_fill.ll. Each lane writes its own pixel,
; without any group storage or a collective copy.
source_filename = "imageblock_reference"
target triple = "air64-apple-ios16.5.0"

declare void @air.write_texture_2d.v4f16(ptr addrspace(1), <2 x i32>, <4 x half>, i32, i32)

define void @direct(ptr addrspace(1) %dest, <2 x i16> %lane, <2 x i16> %shape, <2 x i16> %group) {
  %origin = mul <2 x i16> %group, %shape
  %base = zext <2 x i16> %origin to <2 x i32>
  %local = zext <2 x i16> %lane to <2 x i32>
  %pixel = add <2 x i32> %base, %local
  call void @air.write_texture_2d.v4f16(ptr addrspace(1) %dest, <2 x i32> %pixel,
       <4 x half> <half 0xH3C00, half 0xH3800, half 0xH0000, half 0xH3C00>, i32 0, i32 0)
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @direct, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5, !6}
!3 = !{i32 0, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<half, write>"}
!4 = !{i32 1, !"air.thread_position_in_threadgroup", !"air.arg_type_name", !"ushort2"}
!5 = !{i32 2, !"air.threads_per_threadgroup", !"air.arg_type_name", !"ushort2"}
!6 = !{i32 3, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"ushort2"}
