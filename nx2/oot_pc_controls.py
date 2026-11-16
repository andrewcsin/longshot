"""Instruction-checked keyboard action hooks for the supported game. No native executable patching."""
import oot_wide
# All hooks must match together; never apply partial controls or an unvalidated selector draw hook.
SITES = (
    (0x8019b6e0, 0xf95de009, ""), # native direct equip API
    (0x833c6860, 0xd503237f, ""), # native direct equip API
    (0x81231c00, 0xd503237f, ""), # native direct equip API

    (0x833e9800, 0xd503237f, ""), # native item focus/selection transition
    (0x802eda10, 0xd503237f, ""), # validate the native close method used on keyboard release
    (0x8379bc90, 0x3946a008, "{ extern int hos_pc_wheel_hide(Ctx*); if (hos_pc_wheel_hide(c)) return; }"),
    (0x80594e80, 0xf9402a68, "{ extern uint64_t hos_pc_input(Ctx*,uint64_t,uint64_t); c->x[28]=hos_pc_input(c,c->x[19],c->x[28]); }"),
    (0x8081c388, 0x39400108, "{ extern uint32_t hos_pc_roll(Ctx*,uint64_t,uint32_t,int); c->x[8]=hos_pc_roll(c,c->x[20],(uint32_t)c->x[8],0); }"),
    (0x8081c390, 0x39795a88, "{ extern uint32_t hos_pc_roll(Ctx*,uint64_t,uint32_t,int); c->x[8]=hos_pc_roll(c,c->x[20],(uint32_t)c->x[8],1); }"),
)
def install(lifter,img):
    try:
        if any(img.word(pc)!=word for pc,word,_ in SITES):
            raise RuntimeError("PC controls: unsupported input sites; refusing a partial mod installation")
    except Exception as e:
        raise RuntimeError("Cannot validate PC control instruction sites") from e
    for pc,_,code in SITES:
        if not code:continue
        lifter.after[pc]=(lifter.after.get(pc,"")+"\n"+code).lstrip()
    print("PC controls: input hooks and native selector draw hook installed")
    return len(SITES)
