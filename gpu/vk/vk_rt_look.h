// The look settings' values for the parts of the renderer that read them (rt_look.h has the settings; the rows are in vk_menu.cpp, the steps in opts.rt_look). Header only.
#pragma once

#include "rt_look.h"
#include "vk_menu.h"

namespace mkwvk::rt::look {

/// The Highlights setting (default x1; RX_VK_RT_DI_SPECULAR sets its row for a run): the lantern lights' specular strength against the diffuse term's. The deferred pass
/// (vk_rt_di.cpp) takes it, the control file's `dispec=` being over it while set
inline float highlights() { return value(kHighlights, opts.rt_look[kHighlights]); }

}  // namespace mkwvk::rt::look
