/* The guest layouts the crowd kernels read, by name: the offsets SPEC.md gives for each routine's data. (The hooks'
   own bindings, the routines' registers and frame words, are game/crates/crowd/src/layout.rs's.) Included by
   crowd_kernels.c; the names replaced its literals one for one, the object code unchanged. */
#ifndef CROWD_LAYOUT_H
#define CROWD_LAYOUT_H

/* The bytes of each whole routine's own stack frame below the stack pointer at entry. */
#define CROWD_CAPSULE_FRAME 0x90
#define CROWD_AGENT_FRAME 0x10

/* The candidate block: the bytes' base (a 64-bit address), the plane's two axes, group 0's decoded candidates, the
   time pair; the bytes each routine reads of it. */
#define CROWD_BLOCK_AXIS_U 0x10
#define CROWD_BLOCK_AXIS_W 0x20
#define CROWD_BLOCK_CAND_U 0x30
#define CROWD_BLOCK_CAND_W 0x40
#define CROWD_BLOCK_TIME 0x50
#define CROWD_CAPSULE_BLOCK_BYTES 0x60
#define CROWD_AGENT_BLOCK_BYTES 0x58

/* The candidates' bytes: group g + 1's 8 at the bytes' base + this + 8 g. */
#define CROWD_BYTES_FIRST_GROUP 8

/* A character: its position, velocity, drift, radius, weight, priority; the bytes read from its position on. */
#define CROWD_CHAR_POSITION 0x30
#define CROWD_CHAR_VELOCITY 0x40
#define CROWD_CHAR_DRIFT 0x50
#define CROWD_CHAR_RADIUS 0xa0
#define CROWD_CHAR_WEIGHT 0xd8
#define CROWD_CHAR_PRIORITY 0xdc
#define CROWD_CHAR_READ_BYTES 0xb0

/* The solver's constant table: its rows OFFSET, ONES, STEP, NEVER, PENALTY. */
#define CROWD_CONST_OFFSET 0x40
#define CROWD_CONST_ONES 0x60
#define CROWD_CONST_STEP 0x1e0
#define CROWD_CONST_NEVER 0x250
#define CROWD_CONST_PENALTY 0x2a0

/* The Havok monitor: its stream; the stream's state; the state's recording byte. */
#define CROWD_MONITOR_STREAM 0x3e8
#define CROWD_STREAM_STATE 0x30
#define CROWD_STATE_RECORDING 0x08

#endif
