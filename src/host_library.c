#include "host.h"
#include "check.h"
#include "launch.h"
#include "bridge/cgdisplay.h"
#include "bridge/iokit.h"
#include "bridge/directories.h"
#include "bridge/longtail.h"
#include "bridge/saved_settings.h"
#include "bridge/window.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdlib.h>

int s32_selftest_main(int argc, char **argv);
int launch_from_bundle(struct launch *out);
char *launch_bundle_executable(const char *path);
int launch_script_prepared(const char *bundle);
void s32_not_loaded_alert(const char *why);
void launch_bundle_releases(const char *bundle, int *least, int *sdk);
void launch_bundle_info(const char *bundle, char *identifier, size_t identifier_size, char *version, size_t version_size);
uint32_t s32_recorded_constant(const char *symbol);
int s32_is_recorded_constant(const char *symbol);
uint32_t s32_objc_host_string_constant(const char *symbol);
void objc_longtail_image_loaded(void);
#ifdef S32_MGL
bridge_fn s32_mgl_bridge(const char *name, int *deferred);
bridge_leaf_fn s32_mgl_leaf(const char *name);
void *s32_mgl_sync(void);
int s32_mgl_presync(void);
void s32_mgl_postsync(int invalidate);
void s32_mgl_glu(struct gcall *c, bridge_fn fn);
void s32_mgl_missing(struct gcall *c);
void mgl_work_describe(char *out, size_t size);
#endif

void bridge_charsets_register(void);
void bridge_xml_parser_register(void);
void bridge_dns_records_register(void);
void bridge_resolver_register(void);
void bridge_bonjour_register(void);

/* every program that uses the window server leaves a port behind in it (macOS 27), so tests that can do without do */
static void refuse_window_server(void)
{
    if (!s32_headless() || !getenv("S32_NO_WINDOW_SERVER")) return;
    void (*deny)(bool) = (void (*)(bool))dlsym(RTLD_DEFAULT, "CGSSetDenyWindowServerConnections");
    if (deny) deny(true);
}

static void terminating(CFNotificationCenterRef center, void *observer, CFNotificationName name, const void *object, CFDictionaryRef info)
{
    (void)center; (void)observer; (void)name; (void)object; (void)info;
    bridge_app_terminating();
}

static void register_bridges(void)
{
    refuse_window_server();
    CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), NULL, terminating, CFSTR("NSApplicationWillTerminateNotification"),
                                    NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
    s32_input_script_init();
    bridge_generated_register();
    bridge_iokit_register();
    bridge_accelerate_register();
    bridge_lapack_register();
    bridge_zlib_register();
    bridge_bzip2_register();
    bridge_icu_register();
    bridge_curl_register();
    bridge_charsets_register();
    bridge_xml_parser_register();
    bridge_dns_records_register();
    bridge_resolver_register();
    bridge_bonjour_register();
    bridge_objc_register();
    bridge_ns_functions_register();
    bridge_ns_tables_register();
    bridge_corevideo_register();
    bridge_coremedia_register();
    bridge_carbon_core_register();
    bridge_carbon_services_register();
    bridge_carbon_avl_register();
    bridge_carbon_files_register();
    bridge_carbon_fsspec_register();
    bridge_carbon_aliases_register();
    bridge_carbon_folders_register();
    bridge_carbon_resources_register();
    bridge_carbon_misc_register();
    bridge_ot_utilities_register();
    bridge_open_transport_register();
    bridge_glut_register();
    bridge_agl_memory_register();
    bridge_video_decode_register();
    bridge_opencl_register();
    bridge_address_book_register();
    bridge_javascript_register();
    bridge_xpc_register();
    bridge_compression_register();
    bridge_java_register();
    bridge_draw_sprocket_register();
    bridge_vimage_register();
    bridge_power_register();
    bridge_carbon_events_register();
    bridge_carbon_windows_register();
    bridge_carbon_menus_register();
    bridge_carbon_collections_register();
    bridge_carbon_controls_register();
    bridge_carbon_hiview_register();
    bridge_carbon_control_text_register();
    bridge_carbon_appearance_register();
    bridge_carbon_control_views_register();
    bridge_carbon_control_hiviews_register();
    bridge_carbon_control_rest_register();
    bridge_carbon_hiobject_register();
    bridge_carbon_drag_toolbar_register();
    bridge_carbon_ui_misc_register();
    bridge_carbon_displays_register();
    bridge_graphics_register();
    bridge_glu_context_register();
    bridge_cf_register();
    bridge_audio_register();
    bridge_quicktime_register();
    bridge_text_register();
    bridge_colorsync_register();
    bridge_printing_register();
    bridge_icons_register();
    bridge_longtail_register();
    bridge_security_register();
    bridge_carbon_textedit_register();
    bridge_carbon_dialogs_register();
    bridge_cg_events_register();
    bridge_carbon_lists_register();
    bridge_carbon_tsm_register();
    bridge_nav_services_register();
    bridge_mlte_register();
    bridge_data_browser_register();
    bridge_color_picker_register();
    bridge_aec_register();
    bridge_cfm_register();
}

static int is_constant(const char *symbol)
{
    return s32_is_recorded_constant(symbol) || s32_objc_is_host_string_constant(symbol);
}

const struct s32_host s32_host_table = {
    .register_bridges = register_bridges,
    .selftest = s32_selftest_main,
    .check = s32_check_main,
    .launch = launch_from_bundle,
    .bundle_executable = launch_bundle_executable,
    .script_prepared = launch_script_prepared,
    .bundle_info = launch_bundle_info,
    .bundle_releases = launch_bundle_releases,
    .not_loaded = s32_not_loaded_alert,
    .quicktime_prewarm = bridge_quicktime_prewarm,
    .frameworks_loaded = objc_longtail_image_loaded,
    .recorded_constant = s32_recorded_constant,
    .string_constant = s32_objc_host_string_constant,
    .is_constant = is_constant,
    .fold_name = s32_fold_name,
    .steamclient_open = s32_steamclient_open,
    .steamclient_handle = s32_steamclient_handle,
    .steamclient_symbol = s32_steamclient_symbol,
    .steamclient_dladdr = s32_steamclient_dladdr,
    .display_mode = s32_display_mode,
    .display_native = s32_display_native,
    .display_switch = s32_display_switch,
    .gl_drawn = s32_gl_drawn,
    .steady_frames = s32_cgl_steady_frames,
    .saved_setting = s32_saved_setting,
    .title_bar_height = s32_title_bar_height,
    .main_run_loop = s32_main_run_loop,
    .gl_leaves = bridge_gl_leaves,
    .gl_leaf_count = &bridge_gl_leaf_count,
    .cgl_leaves = bridge_cgl_leaves,
    .cgl_leaf_count = &bridge_cgl_leaf_count,
    .objc_leaves = bridge_objc_leaves,
    .objc_leaf_count = &bridge_objc_leaf_count,
#ifdef S32_MGL
    .mgl_bridge = s32_mgl_bridge,
    .mgl_sync = s32_mgl_sync,
    .mgl_leaf = s32_mgl_leaf,
    .mgl_presync = s32_mgl_presync,
    .mgl_postsync = s32_mgl_postsync,
    .mgl_glu = s32_mgl_glu,
    .mgl_missing = s32_mgl_missing,
    .mgl_shaders = mgl_work_describe,
#endif
};
