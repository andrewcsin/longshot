#include "../gpu/vk/dlss_nr_controls.h"
#include <cassert>
#include <cstdio>
using namespace mkwvk::dlss_nr;
int main() {
    Comparison c;
    assert(c.override_for(false, false) == -1);
    c.enter(true);
    assert(c.override_for(false, false) == 1);
    assert(c.override_for(true, true) == 0);
    assert(c.override_for(false, true) == 1); // Releasing Hold restores without a persistent enable write.
    c.toggle();
    assert(c.override_for(false, true) == 0 && c.override_for(true, true) == 0);
    c.toggle();
    assert(c.override_for(false, false) == 1);
    for(int i=0;i<1000;++i) c.toggle();
    assert(c.on);
    c.leave();
    assert(c.override_for(true,true) == -1);
    c.enter(false); // Compare Original -> temporarily enable -> exit returns control to saved Original.
    c.toggle(); assert(c.override_for(false,false) == 1);
    c.leave(); assert(c.override_for(false,false) == -1);
    c.enter(true);
    c.shortcut(true, true, false); assert(!c.on);
    for(int i=0;i<1000;++i) c.shortcut(true, true, false);
    assert(!c.on); // Autorepeat/held key must not toggle the model repeatedly.
    c.shortcut(false, false, false);
    c.shortcut(false, true, false); assert(c.on); // Queued short tap, missed by polling.
    c.shortcut(false, false, false);
    c.shortcut(true, true, true); assert(c.on && c.override_for(true,true)==0);
    c.shortcut(false, false, true); assert(c.on && c.override_for(false,true)==1);
    std::puts("NR temporary request, Toggle/Hold/exit: PASS");
}
