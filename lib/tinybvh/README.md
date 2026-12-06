# TinyBVH

BVH construction for the software raytracing path: https://github.com/jbikker/tinybvh

- Version: 1.9.2 (commit 58439efd892f6738f7ffc4e7fcf3cd50ecb9a3b2)
- License: MIT, see LICENSE
- Files: the library headers from the repository root, unmodified. `tiny_bvh.h` includes the others,
  so they have to stay together.

The GPU traversal in `runtime/shaders/hlsl/TraverseCWBVH.hlsl` is an HLSL port of the library's
`kernels/traverse_cwbvh.slang` and has to match how the BVH is built here. In particular
`CWBVH_COMPRESSED_TRIS` must be defined (or not) in both.

To update, copy the same six headers and LICENSE from a newer release, then check the
traversal kernel and the changelog for changes to the CWBVH node or triangle layout.
