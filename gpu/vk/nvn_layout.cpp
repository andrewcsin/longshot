// The NVN texture layout (host/nvn_layout.c: sizes, level offsets, block heights, linear strides; pure arithmetic, no
// state), built into the renderer as its own copy: the host links the same file, so the two agree by construction and the
// renderer asks the host for no layout (MkwVkHost's tex_level_offset, fmt_bpb, tex_level_tiles and tex_linear_stride before
// version 90). Its functions hidden: the module's own, never the executable's same names.
#pragma GCC visibility push(hidden)
#include "../../host/nvn_layout.c"
#pragma GCC visibility pop
