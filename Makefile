CLANG := $(shell xcrun --find clang)
LIBTOOL := $(shell xcrun --find libtool)
SDK := $(shell xcrun --sdk macosx --show-sdk-path)
BUILD := build
# Apple's python3 adds /usr/local/include, where old copies of system headers may lie
unexport CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH OBJC_INCLUDE_PATH OBJCPLUS_INCLUDE_PATH LIBRARY_PATH
WARN := -Wall -Wextra -Werror -Wno-unused-parameter
COMMON := -isysroot $(SDK) -O2 -g -fdebug-compilation-dir=. -std=gnu11 $(WARN)

SOURCES := src/main.c src/host.c src/host_library.c src/launch.c src/launch_bare.c src/imports.c src/check.c src/log.c src/record.c src/ending.c src/footprint.c src/gmem.c src/fork_locks.c src/selftest.c \
	src/loader/loader.c \
	src/cpu/cpu.c src/cpu/shared_faults.c src/cpu/compat32.m src/cpu/compat32.S src/reserve.S \
	src/interp/decode.c src/interp/interp.c src/interp/low_page.c src/interp/level.m src/interp/x87.c src/interp/sse.c src/interp/forms.c \
	src/bridge/bridge.c src/bridge/format.c src/bridge/libc.c src/bridge/malloc_zone.c src/bridge/stdio.c \
	src/bridge/system.c src/bridge/posix.c src/bridge/iokit.c src/bridge/iokit_registry.m src/bridge/iohid.c src/bridge/hid_pads.m src/bridge/hid_input.m src/bridge/iohid_plugin.m src/bridge/disc_drive.c src/bridge/optical_drive.m src/bridge/forcefeedback.c src/bridge/iokit_more.c src/bridge/iokit_extra.c src/bridge/iokit_mig.c src/bridge/iohidsystem.c src/bridge/iosurface.c src/bridge/accelerate.c src/bridge/lapack.c src/bridge/zlib.c src/bridge/bzip2.c src/bridge/icu.c src/bridge/curl.c src/bridge/pthread.c src/bridge/main_jobs.c src/bridge/sleep.c src/bridge/math.c src/bridge/cxx.c \
	src/bridge/handles.c src/bridge/window.c src/bridge/carbon_core.c src/bridge/carbon_services.c src/bridge/carbon_avl.c src/bridge/carbon_files.c src/bridge/carbon_fsspec.c src/bridge/carbon_aliases.c src/bridge/carbon_folders.c src/bridge/carbon_resources.c src/bridge/carbon_misc.c src/bridge/open_transport.c src/bridge/ot_utilities.c src/bridge/glut.m src/bridge/glut_draw.c src/bridge/glut_tubes.c src/bridge/glu_context.c src/bridge/agl_memory.c src/bridge/video_decode.c src/bridge/opencl.c src/bridge/address_book.c src/bridge/javascript.c src/bridge/xpc.m src/bridge/compression.c src/bridge/java.c src/bridge/java_vm.c src/bridge/java_natives.c src/bridge/draw_sprocket.c src/bridge/vimage.c src/bridge/power.c \
	src/bridge/carbon_events.m src/bridge/carbon_windows.m src/bridge/carbon_menus.m src/bridge/carbon_menu_track.m src/bridge/carbon_menu_host.m src/bridge/carbon_help.m src/bridge/carbon_menu_extra.m src/bridge/carbon_menu_cocoa.m src/bridge/carbon_menu_drawn.m src/bridge/carbon_menu_defs.m src/bridge/carbon_displays.m src/bridge/carbon_hiobject.m src/bridge/carbon_wm.c src/bridge/carbon_drag_toolbar.m src/bridge/carbon_ui_misc.m \
	src/bridge/carbon_collections.c src/bridge/carbon_ctl_qd.c src/bridge/carbon_controls.m src/bridge/carbon_control_draw.m src/bridge/carbon_control_events.m src/bridge/carbon_control_api.m src/bridge/carbon_control_kinds.m src/bridge/carbon_hiview.m src/bridge/carbon_control_text.m src/bridge/carbon_control_menu.m src/bridge/carbon_control_nib.m src/bridge/carbon_appearance.m src/bridge/carbon_control_views.m src/bridge/carbon_control_hiviews.m src/bridge/carbon_control_rest.m \
	src/bridge/carbon_textedit.m src/bridge/carbon_dialogs.m src/bridge/carbon_lists.m src/bridge/carbon_tsm.m \
	src/bridge/gl.c src/bridge/glprogram.c src/bridge/cgl.m src/bridge/cgdisplay.m src/bridge/saved_settings.m src/bridge/frame_pace.c src/bridge/screen_memory.m src/bridge/nsopengl.m src/bridge/cocoa_display.m \
	src/bridge/agl.m \
	src/bridge/cgimage.c \
	src/bridge/cf_core.c src/bridge/cf_string.c src/bridge/cf_collections.c src/bridge/cf_types.c \
	src/bridge/cf_url.c src/bridge/cf_bundle.c src/bridge/cf_prefs.c src/bridge/cf_runloop.c src/bridge/cf_stream.c \
	src/bridge/objc_runtime.m src/bridge/objc_runtime_more.m src/bridge/objc_layouts.m src/bridge/objc_variables.m src/bridge/cocoa_functions.m src/bridge/constants.m src/bridge/objc_msg.m src/bridge/objc_foundation.m src/bridge/objc_types.c src/bridge/objc_prefs.c src/bridge/ns_functions.m src/bridge/ns_tables.m src/bridge/qc_view.m src/bridge/corevideo.c src/bridge/coremedia.c \
	src/bridge/audio.c src/bridge/audio_hal.c src/bridge/audio_unit.c src/bridge/audio_toolbox.c src/bridge/audio_fill.c src/bridge/sound.c src/bridge/sound_headers.c src/bridge/sound_system.c src/bridge/sound_converter.c src/bridge/sound_input.c src/bridge/openal.c src/bridge/alut.c src/bridge/mace.c src/bridge/audio_players.c src/bridge/music.c src/bridge/audio_codec.c src/bridge/audio_misc.c src/bridge/au_listener.c src/bridge/audio_queue.c src/bridge/midi.c src/bridge/speech.c src/bridge/input_script.m src/bridge/steamclient.c src/bridge/steam_servers.c src/bridge/generated.c \
	src/bridge/qt_components.c src/bridge/qt_time.c src/bridge/qt_quickdraw.c src/bridge/qt_atoms.c \
	src/bridge/qt_dataref.c src/bridge/qt_userdata.c src/bridge/qt_matrix.c src/bridge/qt_shapes.c src/bridge/qt_handlers.c src/bridge/qt_music.c src/bridge/qt_tune.c src/bridge/qt_sc_audio.c src/bridge/qt_effects.c src/bridge/qt_curves.c src/bridge/qt_data_parts.c src/bridge/qt_sprite_media.c src/bridge/qt_movies.c src/bridge/qt_file.c src/bridge/qt_qtkit.m src/bridge/qt_qtkit_objects.m src/bridge/qt_views.m src/bridge/qt_nsmovie.m src/bridge/qt_controller.c src/bridge/qt_codecs.c src/bridge/qt_graphics.c src/bridge/qt_vt.c src/bridge/qt_oldvideo.c src/bridge/oldcodecs.c src/bridge/qt_sorenson.c src/bridge/qt_icm.c src/bridge/qt_pict.c src/bridge/qt_playback.c src/bridge/qt_sc.c src/bridge/qt_mediaio.m src/bridge/qt_dv.c src/bridge/qt_sound.c src/bridge/qt_recompress.c \
	src/bridge/qt_rest.c src/bridge/qt_samples.c src/bridge/qt_editstate.c src/bridge/qt_extract.c src/bridge/qt_sounddesc.c \
	src/bridge/qt_movie_rest.c src/bridge/qt_tasking.c src/bridge/qt_metadata.c src/bridge/qt_services.c \
	src/bridge/qt_icm_rest.c \
	src/bridge/qt_sprites.c \
	src/bridge/qt_tweens.c \
	src/bridge/qt_vr.c \
	src/bridge/qt_qts.c src/bridge/qt_movie_view.m src/bridge/qt_window_port.m \
	src/bridge/fonts.c src/bridge/font_files.c src/bridge/qd_text.c src/bridge/atsui.c \
	src/bridge/qd_region.c src/bridge/qd_draw.c src/bridge/qd_misc.c src/bridge/qd_color.c src/bridge/qd_picture.c src/bridge/qd_cursor.m src/bridge/qd_context.c src/bridge/colorsync.c src/bridge/colorsync_match.c \
	src/bridge/printing.c src/bridge/printing_panels.m \
	src/bridge/longtail.c src/bridge/url_access.c src/bridge/url_download.m src/bridge/objc_longtail.m src/bridge/game_center.m src/bridge/silent_servers.m src/bridge/label_width.m src/bridge/thread_alert.m src/bridge/thread_redraw.m src/bridge/ui_threads.m src/bridge/objc_defaults.m src/bridge/language_settings.m src/bridge/layer_geometry.m src/bridge/cursor_rects.m src/bridge/hidden_cursor.m src/bridge/color_profiles.m src/bridge/print_info.m src/bridge/ci_kernels.m src/bridge/objc_memory.m src/bridge/objc_bundles.m src/bridge/qt_capture.m src/bridge/objc_old_rules.m \
	src/bridge/security.c src/bridge/security_auth.c src/bridge/security_keychain.c src/bridge/security_ssl.c src/bridge/security_cssm.c src/bridge/security_cssm_api.c src/bridge/security_objects.c src/bridge/security_data.c src/bridge/security_asn1.c src/bridge/security_messages.c src/bridge/security_code.c \
	src/bridge/obsolete.c src/bridge/mach_rest.c src/bridge/other_task.c src/bridge/system_calls.c src/bridge/ae_desc.c src/bridge/dictionary.c \
	src/bridge/icons.m src/bridge/icon_refs.m src/bridge/image_reps.m src/bridge/image_data.m src/bridge/window_surface.m \
	src/bridge/panels.m src/bridge/nav_services.m src/bridge/mlte.m src/bridge/mlte_layout.m src/bridge/mlte_rtf.m src/bridge/data_browser.m src/bridge/data_browser_view.m src/bridge/data_browser_more.m src/bridge/color_picker.m \
	src/bridge/dispatch.c src/bridge/longdouble.c src/bridge/signals.c src/bridge/exceptions.c src/bridge/process.c src/bridge/mach_more.c src/bridge/files_more.c src/bridge/old_paths.c src/bridge/saved_settings.c src/bridge/attrlist.c src/bridge/net_more.c src/bridge/stdio_more.c src/bridge/libc_more.c src/bridge/libc_rest.c src/bridge/libc_newer.c src/bridge/directories.c src/bridge/dl.c src/bridge/system_log.c src/bridge/charsets.c src/bridge/xml_parser.c src/bridge/dns_records.c src/bridge/resolver.c src/bridge/launch.c src/bridge/login_records.c src/bridge/databases.c src/bridge/system_rest.c src/bridge/macho.c src/bridge/bonjour.c \
	src/bridge/aec.c src/bridge/ae_more.c src/bridge/ae_host.c src/bridge/atsui_more.c src/bridge/atsfont.c src/bridge/text_utils.c src/bridge/fs_more.c src/bridge/copied_links.c src/bridge/ls_more.c src/bridge/osa.c src/bridge/applet.m src/bridge/ax.c src/bridge/core_leftovers.c src/bridge/hi_more.c src/bridge/ic.c src/bridge/ink.c src/bridge/cg_more.c src/bridge/cg_events.m src/bridge/cfnet_more.c src/bridge/colorsync_cf.c src/bridge/misc_more.c src/bridge/font_panel.m src/bridge/keychain_kc.c src/bridge/speech_recognition.c \
	src/bridge/cfm.c src/bridge/cf_more.c src/bridge/cf_net.c src/bridge/cg_extra.c src/bridge/gl_more.c src/bridge/surface_texture.c src/bridge/ct_more.c src/bridge/font_guard.m src/bridge/unicode_converter.c src/bridge/thread_manager.c src/bridge/mp_services.c src/bridge/cs_misc.c src/bridge/fs_extra.c src/bridge/directories.m src/bridge/keyboard_layouts.m src/bridge/ls_open.m src/fixes/fixes.c src/fixes/portal_fonts.c src/fixes/zuma_revenge_capture.c src/fixes/zuma_revenge_aspect.c \
	src/fixes/age_of_empires_3_shaders.c src/fixes/bioshock_infinite_displays.c src/fixes/bioshock_infinite_physics.c src/fixes/popcap_sound_release.c src/fixes/zuma_revenge_name_box.c src/fixes/zuma_revenge_title_bar.c src/fixes/shank_film_edge.c src/fixes/shank_picture_shape.c src/fixes/shank_lost_time.c src/fixes/half_life_steam.c src/fixes/half_life_properties.c src/fixes/half_life_classes.c src/fixes/half_life_demos.c src/fixes/half_life_menus.c src/fixes/source_events.c src/fixes/source_window.c src/fixes/source_panels.c src/fixes/source_shaders.c src/fixes/source_workers.c src/fixes/source_drawing.c src/fixes/left_4_dead_2_steam.c src/fixes/garrys_mod_formats.c src/fixes/garrys_mod_shaders.c src/fixes/garrys_mod_drawing.c src/fixes/age_of_wonders_3_launcher.c src/fixes/duke_nukem_forever_focus.c src/fixes/civilization_iv_messages.c src/fixes/civilization_iv_sizes.c src/fixes/aspyr_first_display.c src/fixes/equilibrio_full_screen.c src/fixes/steady_frames.c src/fixes/wheres_waldo_clock.c src/fixes/wheres_waldo_video_levels.c src/fixes/wheres_waldo_wide_picture.c src/fixes/max_payne_3_film.c src/fixes/max_payne_3_memory.c src/fixes/mini_ninjas_pointer.c src/fixes/mini_ninjas_pause.c src/fixes/mini_ninjas_speed.c src/fixes/mini_ninjas_grass.c src/fixes/scrabble_journey_scenery.c src/fixes/eon_exceptions.c
MGL_SOURCES := $(wildcard src/mgl/*.m src/mgl/*.c)
# arm64: what needs no framework is the runtime itself, the rest is libs32host.dylib, opened when a program needs it
ENGINE_SOURCES := src/main.c src/launch_bare.c src/host.c src/imports.c src/log.c src/record.c src/ending.c src/footprint.c src/gmem.c src/fork_locks.c src/loader/loader.c \
	src/cpu/cpu.c src/cpu/shared_faults.c src/cpu/compat32.m src/cpu/compat32.S src/reserve.S $(filter src/interp/% src/fixes/%,$(SOURCES))
CORE_SOURCES := $(ENGINE_SOURCES) \
	$(addprefix src/bridge/,bridge.c format.c handles.c libc.c libc_more.c libc_rest.c libc_newer.c malloc_zone.c stdio.c stdio_more.c \
	system.c system_rest.c system_log.c posix.c pthread.c main_jobs.c sleep.c math.c longdouble.c cxx.c dispatch.c signals.c exceptions.c process.c mach_more.c other_task.c system_calls.c \
	files_more.c old_paths.c directories.c attrlist.c net_more.c dl.c macho.c launch.c login_records.c databases.c)
HOST_SOURCES := $(filter-out $(CORE_SOURCES),$(SOURCES)) $(MGL_SOURCES)
CLANGXX := $(shell xcrun --find clang++)
# the lists below need the downloaded sources: make fetches them, then reads this file again
ifneq ($(filter-out clean,$(or $(MAKECMDGOALS),all)),)
-include vendor/shader-tools.mk
endif
GLSLANG_SOURCES := $(filter-out %/SpvTools.cpp,$(wildcard vendor/glslang/glslang/MachineIndependent/*.cpp \
	vendor/glslang/glslang/MachineIndependent/preprocessor/*.cpp vendor/glslang/glslang/GenericCodeGen/*.cpp \
	vendor/glslang/SPIRV/*.cpp)) vendor/glslang/glslang/OSDependent/Unix/ossource.cpp \
	vendor/glslang/glslang/ResourceLimits/ResourceLimits.cpp
SPIRV_CROSS_SOURCES := $(addprefix vendor/SPIRV-Cross/,spirv_cross.cpp spirv_parser.cpp spirv_cross_parsed_ir.cpp \
	spirv_cfg.cpp spirv_glsl.cpp spirv_msl.cpp spirv_cross_util.cpp)
SHADER_CXX := $(CLANGXX) -arch arm64 -mmacosx-version-min=11.0 -isysroot $(SDK) -stdlib++-isystem $(SDK)/usr/include/c++/v1 \
	-std=c++17 -O2 -DNDEBUG -DENABLE_OPT=0 \
	-Ivendor/glslang -Ivendor/glslang-generated -Ivendor/SPIRV-Cross
MGL_CXX_SOURCES := $(wildcard src/mgl/*.cpp)
TRANSLATOR_ID := $(shell cat src/mgl/shader.cpp src/mgl/shader.h src/mgl/glsl_legacy.cpp src/mgl/glsl_legacy.h \
	tools/fetch_shader_tools.py | shasum | cut -c1-16)
SHADER_OBJECTS := $(patsubst vendor/%.cpp,$(BUILD)/arm64/shader/%.o,$(GLSLANG_SOURCES) $(SPIRV_CROSS_SOURCES)) \
	$(patsubst src/mgl/%.cpp,$(BUILD)/arm64/shader/mgl/%.o,$(MGL_CXX_SOURCES))
SHADER_LIB := $(BUILD)/arm64/libmglshader.a
FRAMEWORKS := -framework CoreFoundation -framework Foundation -framework AppKit -framework OpenGL \
	-framework AudioToolbox -framework AudioUnit -framework CoreAudio -framework IOKit -framework ApplicationServices -framework Carbon \
	-framework SystemConfiguration -framework Accelerate -framework CoreText -framework ImageIO -framework VideoToolbox -framework CoreMedia -framework CoreVideo -framework AVFoundation -framework OpenAL -framework CoreMIDI -framework ColorSync -framework Security -framework DiskArbitration -framework IOSurface -framework ForceFeedback -framework QuartzCore -lz -lbz2 -lffi -liconv -lresolv -lexpat -licucore -lcurl -lcompression

NO_HUGE := $(shell printf 'int main(void){return 0;}\n' | $(CLANG) -arch x86_64 -isysroot $(SDK) -x c - -Wl,-no_huge -o /dev/null >/dev/null 2>&1 && echo ,-no_huge)
X86_LAYOUT := -Wl,-no_pie,-pagezero_size,0x1000,-segaddr,__TEXT,0x100000000,-segaddr,__LEGACY,0x1000,-segprot,__LEGACY,rwx,rwx,-segaddr,__LINKEDIT,0x110000000$(NO_HUGE)

# the same source gives the same files in every folder
export ZERO_AR_DATE := 1
RELATIVE := -Wl,-oso_prefix,"$(CURDIR)/"

.PHONY: all x86_64 arm64 x64 both clean guests test check test-all app unit unit-live fuzz fuzz-live reference runtime games

all: arm64
both: x86_64 arm64

x86_64: $(BUILD)/x86_64/32silicon
arm64: $(BUILD)/arm64/32silicon
x64: $(BUILD)/arm64/x64silicon

objects = $(patsubst src/%,$(BUILD)/$(1)/objects/%.o,$(2))
X86_64 := $(CLANG) -arch x86_64 -mmacosx-version-min=10.15 -isysroot $(SDK)
ARM64 := $(CLANG) -arch arm64 -mmacosx-version-min=11.0 -isysroot $(SDK)

$(BUILD)/x86_64/objects/%.o: src/% Makefile
	@mkdir -p $(dir $@)
	$(X86_64) $(COMMON) -MMD -MP -c $< -o $@

$(BUILD)/arm64/objects/%.o: src/% Makefile
	@mkdir -p $(dir $@)
	$(ARM64) $(COMMON) $(WHOLE) -DS32_MGL -DS32_SPLIT -MMD -MP -c $< -o $@

# make LTO=1 BUILD=build/lto: the arm64 build optimised across files. The jumps between run loops in level.m do not survive that.
WHOLE := $(if $(LTO),-flto=thin)
$(BUILD)/arm64/objects/interp/level.m.o: WHOLE :=

-include $(patsubst %.o,%.d,$(call objects,x86_64,$(SOURCES)) $(call objects,arm64,$(SOURCES) $(MGL_SOURCES)))

$(BUILD)/x86_64/32silicon: $(call objects,x86_64,$(SOURCES)) Makefile
	$(X86_64) $(X86_LAYOUT) $(RELATIVE) $(call objects,x86_64,$(SOURCES)) $(FRAMEWORKS) -o $@
	@legacy=$$(otool -l $@ | awk '/segname __LEGACY$$/ { getline; getline; print $$2; exit }'); \
	if [ -z "$$legacy" ] || [ $$((legacy)) -eq 0 ]; then \
		echo "32silicon: the linker moved the low-memory reservation; this build would be killed at launch" >&2; \
		rm -f $@; exit 1; \
	fi
	codesign --force --sign - $@
	$(NEXT_SECOND)

# make compares whole seconds: a change right after a build would look as old as the build
NEXT_SECOND := @python3 -c 'import time; time.sleep(1 - time.time() % 1)'

JOIN := $(ARM64) $(RELATIVE) -r -nostdlib -Wl,-keep_private_externs
comma := ,
LINK := $(BUILD)/arm64/link
ENGINE_OBJECTS := $(call objects,arm64,$(ENGINE_SOURCES))
BRIDGE_OBJECTS := $(call objects,arm64,$(filter-out $(ENGINE_SOURCES),$(CORE_SOURCES)))
HOST_OBJECTS := $(call objects,arm64,$(HOST_SOURCES))
LTO_CACHE := -Wl$(comma)-cache_path_lto$(comma)$(LINK)/lto
CORE_INPUT := $(if $(LTO),$(ENGINE_OBJECTS) $(BRIDGE_OBJECTS) -flto=thin $(LTO_CACHE) -Wl$(comma)-export_dynamic,$(LINK)/engine.o $(LINK)/bridges.o)
HOST_INPUT := $(if $(LTO),$(HOST_OBJECTS) -flto=thin $(LTO_CACHE),$(LINK)/host.o)
# the two files know by it that they belong together
NAMED := -Wl,-sectcreate,__TEXT,__build,$(LINK)/build
CORE_LINK := $(ARM64) $(RELATIVE) $(CORE_INPUT) -lobjc
HOST_LINK = $(ARM64) $(RELATIVE) $(HOST_INPUT) $(SHADER_LIB) -lc++ $(FRAMEWORKS) -framework Metal -bundle -bundle_loader $(LINK)/32silicon \
	$(NAMED)
TRIAL := -Wl,-no_fixup_chains -o $(LINK)/trial

$(BUILD)/arm64/32silicon: $(call objects,arm64,$(CORE_SOURCES) $(HOST_SOURCES)) $(SHADER_LIB) tools/lazy_imports.py Makefile
	@mkdir -p $(LINK)
ifndef LTO
	$(JOIN) $(ENGINE_OBJECTS) -o $(LINK)/engine.o
	$(JOIN) $(BRIDGE_OBJECTS) -o $(LINK)/bridges.o
	$(JOIN) $(HOST_OBJECTS) -o $(LINK)/host.o
endif
	$(CORE_LINK) $(TRIAL)
	python3 tools/lazy_imports.py $(LINK)/trial $(LINK)/core_imports.S $(ENGINE_OBJECTS)
	{ otool -l $(LINK)/trial | grep -A 2 LC_UUID; cat $(LINK)/core_imports.S; } | shasum | cut -c 1-40 | tr -d '\n' > $(LINK)/build
	$(CORE_LINK) $(LINK)/core_imports.S $(NAMED) -o $(LINK)/32silicon
	$(HOST_LINK) $(TRIAL)
	python3 tools/lazy_imports.py $(LINK)/trial $(LINK)/host_imports.S
	$(HOST_LINK) $(LINK)/host_imports.S -o $(LINK)/libs32host.dylib
	codesign --force --sign - $(LINK)/32silicon $(LINK)/libs32host.dylib
	mv -f $(LINK)/libs32host.dylib $(LINK)/32silicon $(BUILD)/arm64/
	$(NEXT_SECOND)

# 64-bit Intel programs: many need the addresses from 0x100000000 on for themselves
X64_SOURCES := src/log.c src/launch.c src/launch_bare.c $(wildcard src/x64/*.c src/x64/*.S src/x64/*.m)
X64_PLACE := 0x300000000
X64_LAYOUT := -Wl,-fixup_chains,-segaddr,__TEXT,$(X64_PLACE),-segaddr,__DATA_CONST,0x308000000,-segaddr,__DATA,0x310000000,-segaddr,__PROGRAM,0x320000000,-segaddr,__LINKEDIT,0x380000000
X64_OBJECTS := $(call objects,arm64,$(X64_SOURCES))
-include $(patsubst %.o,%.d,$(X64_OBJECTS))

$(BUILD)/arm64/x64silicon: $(X64_OBJECTS) Makefile tools/x64_room.py
	$(ARM64) $(RELATIVE) $(X64_LAYOUT) $(X64_OBJECTS) -lobjc -lc++abi -framework CoreFoundation -framework Foundation -o $@.new
	python3 tools/x64_room.py $@.new
	codesign --force --sign - --identifier x64silicon $@.new
	mv $@.new $@

vendor/shader-tools.mk: tools/fetch_shader_tools.py
	python3 tools/fetch_shader_tools.py
	@touch $@

$(BUILD)/arm64/shader/%.o: vendor/%.cpp
	@mkdir -p $(dir $@)
	$(SHADER_CXX) -w -c $< -o $@

$(BUILD)/arm64/shader/mgl/%.o: src/mgl/%.cpp $(MGL_CXX_SOURCES) src/mgl/shader.h src/mgl/glsl_legacy.h
	@mkdir -p $(dir $@)
	$(SHADER_CXX) -Wall -Werror -DMGL_TRANSLATOR_ID='"$(TRANSLATOR_ID)"' -c $< -o $@

$(SHADER_LIB): $(SHADER_OBJECTS)
	rm -f $@
	$(LIBTOOL) -static -no_warning_for_no_symbols -o $@ $(SHADER_OBJECTS)

runtime:
	python3 tools/build_runtime.py
	python3 tools/build_oldcodecs.py

guests: runtime
	python3 tests/build_guest.py

games: arm64 runtime
	python3 tests/games.py

# test: this change on Apple silicon; check: before every push; test-all: before a release
AGAINST := $(if $(wildcard $(PUBLISHED)),--against $(PUBLISHED))
test: arm64 guests
	python3 tests/check_imports.py
	python3 tests/run_tests.py $(AGAINST)

check: both guests
	python3 tests/check_imports.py
	python3 tests/run_tests.py --both $(AGAINST)

test-all: both guests
	python3 tests/check_imports.py
	python3 tests/run_tests.py --all-backends $(AGAINST)

app:
	python3 tools/build_app.py --universal

unit:
	$(MAKE) -C tests/unit build/x87_test_arm64
	set -o pipefail; xz -dc tests/reference/x87.rec.xz | tests/unit/build/x87_test_arm64 --replay -
	$(MAKE) -f tests/unit/sse.mk build/tests/sse_test_arm64
	build/tests/sse_test_arm64 --check-digest tests/reference/sse.digest
	$(MAKE) -f tests/unit/handles.mk handles-check
	$(MAKE) -f tests/unit/cursor.mk cursor-check
	$(MAKE) -f tests/unit/shader_model_3.mk shader-model-3-check
	$(MAKE) arm64
	$(MAKE) -f tests/unit/qt.mk qt-check

unit-live:
	$(MAKE) -C tests/unit x87
	$(MAKE) -f tests/unit/sse.mk sse-test

fuzz: arm64
	python3 tests/fuzz.py
	python3 tests/x64_cpu.py

fuzz-live: both
	python3 tests/fuzz.py --live --count 100000
	python3 tests/x64_cpu.py --live

reference: both
	$(MAKE) -C tests/unit build/x87_test_x86_64
	set -o pipefail; arch -x86_64 tests/unit/build/x87_test_x86_64 --record - --sample 4 | xz -9e > tests/reference/x87.rec.xz
	$(MAKE) -f tests/unit/sse.mk build/tests/sse_test_x86_64
	arch -x86_64 build/tests/sse_test_x86_64 --write-digest tests/reference/sse.digest
	python3 tests/fuzz.py --record
	python3 tests/x64_cpu.py --record

clean:
	rm -f $(BUILD)/x86_64/32silicon $(BUILD)/arm64/32silicon $(BUILD)/arm64/libs32host.dylib
