/*
 * AudioBox: CLAP plug-in user interfaces made with Kay.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <clap/plugin.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * A CLAP extension that lets a plug-in show its user interface inside the host's own window, as a
 * tree of Kay nodes (CZ::AKNode), instead of a window of its own (CLAP's gui extension).
 *
 * The host gives the plug-in a node (a CZ::AKContainer); the plug-in adds whatever it wants to it,
 * and removes it all when asked. The host draws everything around it: a title bar, bypass, presets...
 *
 * Plug-ins run in the host's process, so they use the host's Kay: the same libcz-kay, AKApp, scene,
 * theme and event loop (CZCore). A plug-in links against cz-kay like any Kay app, but never creates
 * an AKApp or runs a loop: they already exist. Timers (CZTimer) and signals work as usual.
 *
 * Kay is a C++ library without a stable ABI yet, so the plug-in says which Kay it was built with
 * (kay_version) and the host only calls create() if it's compatible with its own (see
 * clap_kay_ui_compatible()). Otherwise, and in hosts that don't know this extension, the plug-in
 * still works: hosts can draw its parameters themselves (CLAP's params extension), or use its gui
 * extension if it has one too.
 *
 * The user interface talks to the processing as any CLAP plug-in's does: through its own state and
 * parameters. A parameter the user changes in it reaches the host as CLAP_EVENT_PARAM_VALUE events
 * sent from process() or params.flush() (ask for one with clap_host_params.request_flush()), between
 * CLAP_EVENT_PARAM_GESTURE_BEGIN and CLAP_EVENT_PARAM_GESTURE_END while the user drags.
 *
 * Every function here is called on the main thread (the thread running Kay).
 */

static const char CLAP_EXT_KAY_UI[] = "org.cuarzo.audiobox.kay-ui/1";

/* The Kay version a plug-in was built with: CZ_KAY_VERSION (CZ/AK/CZKayVersion.h) */
#define CLAP_KAY_UI_VERSION(major, minor, patch) \
   (((uint64_t)(major) << 32) | ((uint64_t)(minor) << 16) | (uint64_t)(patch))

/*
 * Whether a plug-in built with Kay @p plugin can run in a host using Kay @p host: the same major
 * version, and while it's 0, the same minor version too.
 */
static inline bool clap_kay_ui_compatible(uint64_t host, uint64_t plugin)
{
   const uint64_t host_major = host >> 32, plugin_major = plugin >> 32;

   if (host_major != plugin_major)
      return false;

   if (host_major == 0)
      return ((host >> 16) & 0xFFFF) == ((plugin >> 16) & 0xFFFF);

   return true;
}

typedef struct clap_plugin_kay_ui
{
   /* CZ_KAY_VERSION of the Kay the plug-in was built with */
   uint64_t kay_version;

   /*
    * Builds the user interface inside @p parent (a CZ::AKNode*, laid out by Yoga): its nodes are
    * created as children of it. There's at most one at a time: it's destroyed before another is
    * created. Returns false if it couldn't (the host then shows something else).
    * [main-thread]
    */
   bool(CLAP_ABI *create)(const clap_plugin_t *plugin, void *parent);

   /*
    * Removes and destroys every node create() added, and stops whatever it started for it (timers,
    * subscriptions). Called before @p parent is destroyed, and before the plug-in is.
    * [main-thread]
    */
   void(CLAP_ABI *destroy)(const clap_plugin_t *plugin);

   /*
    * The size the user interface wants, in logical pixels (Kay's points: the host's scale is
    * applied by Kay). The host makes @p parent this size when it can.
    * [main-thread]
    */
   bool(CLAP_ABI *get_size)(const clap_plugin_t *plugin, uint32_t *width, uint32_t *height);

   /*
    * Whether the user may resize it: @p parent then follows the host's window, and the plug-in's
    * nodes should follow @p parent (flex, percentages).
    * [main-thread]
    */
   bool(CLAP_ABI *can_resize)(const clap_plugin_t *plugin);
} clap_plugin_kay_ui_t;

typedef struct clap_host_kay_ui
{
   /*
    * The plug-in wants another size (in logical pixels). Returns true if the host will make
    * @p parent that size (it may do so later).
    * [main-thread]
    */
   bool(CLAP_ABI *request_resize)(const clap_host_t *host, uint32_t width, uint32_t height);
} clap_host_kay_ui_t;

#ifdef __cplusplus
}
#endif
