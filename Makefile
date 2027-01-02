# Ceus build
# macOS: Homebrew clang/SDL3/FFmpeg, Metal renderer.
# Windows: MSYS2 UCRT64 shell (see docs/BUILD-windows.md), clang + Vulkan renderer.
# Linux: clang + Vulkan renderer, x86-64 or aarch64 (see docs/linux.md).
SHELL := sh
UNAME := $(shell uname -s)
comma := ,
ifneq ($(filter MINGW% MSYS% CYGWIN% Windows_NT,$(UNAME) $(OS)),)
PLATFORM := windows
else ifeq ($(UNAME),Linux)
PLATFORM := linux
else
PLATFORM := macos
endif
PYTHON   ?= python3

# Linux: ARCH (x86_64 / aarch64, default this machine's) picks the target, separately from PLATFORM. The generated code
# differs per arch (AArch64 hosts run the guest's FP/SIMD as inline asm, others use the portable C of simd.h), so a
# cross build has its own generated-<arch>/ and build/<arch>/; SYSROOT is the target's root filesystem (headers, libs).
GEN      ?= generated
ifeq ($(PLATFORM),linux)
HOSTARCH := $(patsubst arm64,aarch64,$(shell uname -m))
ARCH     ?= $(HOSTARCH)
ifneq ($(ARCH),$(HOSTARCH))
CROSS    := --target=$(ARCH)-linux-gnu $(if $(SYSROOT),--sysroot=$(SYSROOT))
GEN      := generated-$(ARCH)
B        ?= build/$(ARCH)
endif
GENSIMD  := --simd $(if $(filter aarch64,$(ARCH)),asm,c)
endif

# B: build dir. MACOS_MIN: oldest macOS to run on (default: this one). DEPS: prefix with SDL3 / FFmpeg instead of
# Homebrew's (make deps). `make app` sets all three (build/mac15, 15.0, build/deps); plain `make` uses none.
B         ?= build
MACOS_MIN ?=
DEPS      ?=
MINFLAG  := $(if $(MACOS_MIN),-mmacosx-version-min=$(MACOS_MIN))
CC       := clang $(MINFLAG) $(CROSS)
CXX      := clang++ $(MINFLAG) $(CROSS)
IMGUI    := third_party/imgui
# GENOPT: the generated code's optimization (-O0 builds in seconds: some lifted functions take clang -O1 minutes)
GENOPT   ?= -O1
GENFLAGS := $(GENOPT) -fno-strict-aliasing -Wno-return-type -Wno-unused-label -fvisibility=hidden -Iruntime

# The game code (made by `make gen` from your own game files) is its own library next to the app (runtime/gamelib.h);
# the app itself holds none of it
# (strip: with no generated code the space between the two would be all that's left, and $(if) takes a lone space as
# true. No comment after the value: make keeps the spaces before it)
GEN_SRC  := $(strip $(wildcard $(GEN)/main/*.c) $(wildcard $(GEN)/sdk/*.c) $(wildcard $(GEN)/subsdk*/*.c))
GEN_OBJ  := $(patsubst %.c,$(B)/obj/%.o,$(patsubst $(GEN)/%,%,$(GEN_SRC))) $(B)/obj/tools/gamelib_entry.o
RT_SRC   := $(wildcard runtime/*.c runtime/*.cpp) $(wildcard runtime/remaster/*.c) $(wildcard runtime/hle/*.c) $(wildcard runtime/services/*.c) \
            $(wildcard runtime/nvn/*.c) $(wildcard runtime/nvn/maxwell/*.c) runtime/platform/$(PLATFORM).c
RT_HDRS  := modloader/src/cm_api.h modloader/core/include/modtopia/modtopia_host.h $(wildcard runtime/*.h runtime/game_addresses/*.h) $(wildcard runtime/platform/*.h) $(wildcard runtime/nvn/*.h) \
            $(wildcard runtime/nvn/maxwell/*.h) $(wildcard runtime/nvn/vulkan/*.h) $(wildcard runtime/ui/*.h)
UI_SRC   := $(wildcard runtime/ui/*.mm)
UI_OBJ   := $(patsubst runtime/%.mm,$(B)/rt/%.o,$(UI_SRC))
IMGUI_OBJ := $(B)/imgui/imgui.o $(B)/imgui/imgui_draw.o $(B)/imgui/imgui_tables.o $(B)/imgui/imgui_widgets.o \
             $(B)/imgui/imgui_impl_sdl3.o

ifeq ($(PLATFORM),macos)
SDL      := $(or $(DEPS),/opt/homebrew/opt/sdl3)
FFMPEG   := $(or $(DEPS),/opt/homebrew/opt/ffmpeg)
EXE      := $(B)/ceus
DEPINC   := -I$(SDL)/include -I$(FFMPEG)/include
LDFLAGS  := -L$(SDL)/lib -lSDL3 -Wl,-rpath,$(SDL)/lib -L$(FFMPEG)/lib -lavformat -lavcodec -lavutil -lswscale -Wl,-rpath,$(FFMPEG)/lib \
            -framework CoreFoundation -framework Foundation -framework Metal -framework MetalFX -framework QuartzCore -framework AppKit -framework ImageIO -framework CoreGraphics -framework UniformTypeIdentifiers
BACKEND_SRC := $(wildcard runtime/nvn/*.m)
BACKEND_OBJ := $(patsubst runtime/%.m,$(B)/rt/%.o,$(BACKEND_SRC))
IMGUI_OBJ += $(B)/imgui/imgui_impl_metal.o
UIFLAGS  := -fobjc-arc
GAMELIB  := $(B)/ceusgame.dylib
GAMELIB_LDFLAGS := -dynamiclib -undefined dynamic_lookup  # (the runtime functions it calls: the app's own)
GAMELIB_SHARED := -shared -Wl,-undefined,dynamic_lookup  # (the same, for the start screen's build: zig cc)
else ifeq ($(PLATFORM),linux)
EXE      := $(B)/ceus
DEPINC   := $(if $(DEPS),-I$(DEPS)/include)
ifeq ($(ARCH),x86_64)
GENARCH  ?= -march=x86-64-v3  # as on Windows: AVX2 + FMA for the lifted FP/SIMD code (checked at startup)
endif
GENFLAGS += $(GENARCH) -fPIC
OSFLAGS  := -Wno-format  # (%llx for uint64_t, which is unsigned long here: the same size)
# shaderc as the system's pkg-config file names it (Arch / Fedora / AOSC ship only libshaderc_shared, issue #22);
# without one -lshaderc (Debian / Ubuntu's libshaderc.so). SHADERC=... overrides it.
SHADERC  ?= $(shell pkg-config --libs shaderc 2>/dev/null || echo -lshaderc)
# -rdynamic: crash backtraces name host functions (runtime/platform/linux.c). DEPS' rpath: a dev build runs without
# LD_LIBRARY_PATH (the AppImage replaces it with its own: tools/linux/package.sh patchelf)
LDFLAGS  := -fuse-ld=lld -rdynamic $(if $(DEPS),-L$(DEPS)/lib -Wl$(comma)-rpath$(comma)$(DEPS)/lib) -lSDL3 -lavformat -lavcodec -lavutil -lswscale \
            -lvulkan $(SHADERC) -lpthread -ldl -lm
BACKEND_SRC := $(wildcard runtime/nvn/vulkan/*.c) $(wildcard runtime/nvn/vulkan/*.cpp)
BACKEND_OBJ := $(patsubst runtime/%.cpp,$(B)/rt/%.o,$(patsubst runtime/%.c,$(B)/rt/%.o,$(BACKEND_SRC)))
IMGUI_OBJ += $(B)/imgui/imgui_impl_vulkan.o
UIFLAGS  := -x c++  # the .mm UI sources are plain C++ apart from __APPLE__ blocks
GAMELIB  := $(B)/ceusgame.so
MODLOADER := $(B)/modloader/libceus-modloader.so
GAMELIB_LDFLAGS := -shared -fuse-ld=lld  # (the runtime functions it calls: the app's own, -rdynamic)
GAMELIB_SHARED := -shared
else
EXE      := $(B)/Ceus.exe
DEPINC   := $(if $(DEPS),-I$(DEPS)/include)
OSFLAGS  := -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX \
            $(if $(RELEASE),-DCEUS_ZIP_BUILD)  # (the log's [info] line: the release zip)
GENARCH  ?= -march=x86-64-v3  # AVX2 + FMA for the lifted FP/SIMD code (simd.h); override for older CPUs
GENFLAGS += -D_FILE_OFFSET_BITS=64 $(GENARCH)
LDFLAGS  := -fuse-ld=lld -Wl,--stack,16777216 $(if $(DEPS),-L$(DEPS)/lib) -lSDL3 -lavformat -lavcodec -lavutil -lswscale \
            -lvulkan-1 -lws2_32 -lwinmm -lgdi32 -lole32 -lshell32 -lcomdlg32 -luuid -lshaderc_shared \
            $(if $(RELEASE),-Wl$(comma)--subsystem$(comma)windows)  # release: no console window (log -> ceus.log + ceus-backup-*.log)
BACKEND_SRC := $(wildcard runtime/nvn/vulkan/*.c) $(wildcard runtime/nvn/vulkan/*.cpp)
BACKEND_OBJ := $(patsubst runtime/%.cpp,$(B)/rt/%.o,$(patsubst runtime/%.c,$(B)/rt/%.o,$(BACKEND_SRC)))
BACKEND_OBJ += $(B)/rt/platform/windows_rc.o  # the .exe's icon (Explorer, taskbar)
WINDRES  ?= windres
IMGUI_OBJ += $(B)/imgui/imgui_impl_vulkan.o
UIFLAGS  := -x c++ $(OSFLAGS)  # the .mm UI sources are plain C++ apart from __APPLE__ blocks
GAMELIB  := $(B)/ceusgame.dll
# the runtime functions it calls: exported by the .exe, linked through its import library
LDFLAGS  += -Wl,--export-all-symbols -Wl,--out-implib,$(B)/Ceus.dll.a
MODLOADER := $(B)/modloader/ceus-modloader.dll
GAMELIB_LDFLAGS := -shared -fuse-ld=lld $(B)/Ceus.dll.a
GAMELIB_SHARED := -shared  # (+ the import library: runtime/gamebuild.c)
endif

# GAMELIB_ID: what the game code library is built from (the generator, the headers it is compiled against, the
# flags). A library with another id is rebuilt by the start screen, never loaded.
GAMELIB_SRCS := tools/game_addresses.py runtime/game_addresses/versions.h $(wildcard runtime/game_addresses/patches_v*.h) tools/gen.py tools/lifter.py tools/analyze.py tools/nso.py tools/passes.py tools/patches.py \
                tools/simd_c.py tools/flagfuse.py tools/regpromote.py tools/za_patches.py tools/ceus_patches.py tools/rando/patch_variants.json tools/gamelib_entry.c runtime/hle/hle_symbols.txt \
                runtime/cpu.h runtime/simd.h runtime/simd_fp.h runtime/gamelib.h
GAMELIB_ID := $(shell (cat $(GAMELIB_SRCS); echo '$(GENFLAGS)') | (shasum -a 256 2>/dev/null || sha256sum) | cut -c1-16)
# The library's own id adds the game's main build ID (what `make gen` generated from: $(GEN)/main/main_build_id.txt),
# so game code for another game version is never loaded (runtime/gamelib.h gamelib_full_id)
GAMELIB_BUILD := $(shell cut -c1-16 $(GEN)/main/main_build_id.txt 2>/dev/null)
GAMELIB_FULL_ID := $(GAMELIB_ID)-$(or $(GAMELIB_BUILD),unknown)
# GAMELIB_BASE_ID: what every compiled piece of it depends on (the headers, the flags, the pinned compiler). The same
# base keeps the start screen's earlier build pieces: only the pieces whose generated C changed are compiled again
# (runtime/gamebuild.c). Another base: everything is compiled again.
GAMELIB_BASE_SRCS := runtime/cpu.h runtime/simd.h runtime/simd_fp.h runtime/gamelib.h tools/fetch_zig.sh
GAMELIB_BASE_ID := $(shell (cat $(GAMELIB_BASE_SRCS); echo '$(GENFLAGS) $(GAMELIB_SHARED)') | \
                     (shasum -a 256 2>/dev/null || sha256sum) | cut -c1-16)

RT_OBJ   := $(patsubst runtime/%.cpp,$(B)/rt/%.o,$(patsubst runtime/%.c,$(B)/rt/%.o,$(RT_SRC)))
RTFLAGS  := -O2 -g -fno-strict-aliasing -Wall -Wno-unused-function -Iruntime -Iruntime/nvn $(DEPINC) $(OSFLAGS)
CXXFLAGS := -O2 -g -std=c++17 -I$(IMGUI) -I$(IMGUI)/backends -Iruntime -Iruntime/nvn $(DEPINC)

all: $(EXE) $(MODLOADER) $(if $(GEN_SRC),$(GAMELIB))

# The Ceus Mod Loader (modloader/): a library of its own, next to the app in modloader/, which the app also runs without.
# It uses nothing of the app's, so it can be replaced alone (runtime/modloader_host.c). Not made on macOS.
ML_DIR   := $(B)/modloader
ML_SRC   := $(wildcard modloader/core/src/*.c modloader/src/*.c)
ML_OBJ   := $(patsubst modloader/%.c,$(B)/ml/%.o,$(ML_SRC))
ML_HDRS  := $(wildcard modloader/core/src/*.h modloader/core/include/modtopia/*.h modloader/src/*.h)
ML_VERSION := $(strip $(shell cat modloader/VERSION))
ML_FLAGS := -std=gnu11 -O2 -g -Wall -Wextra -fno-strict-aliasing -fvisibility=hidden -Imodloader/core/include -Imodloader/core/src \
            -Imodloader/src -DCM_VERSION='"$(ML_VERSION)"' $(if $(filter linux,$(PLATFORM)),-fPIC,-D_FILE_OFFSET_BITS=64)
$(B)/ml/%.o: modloader/%.c $(ML_HDRS) modloader/VERSION
	@mkdir -p $(dir $@)
	$(CC) $(ML_FLAGS) -c $< -o $@
$(ML_DIR)/ceus-modloader.dll: $(ML_OBJ)
	@mkdir -p $(ML_DIR)
	$(CC) -shared -static -fuse-ld=lld -o $@.tmp $^ && mv -f $@.tmp $@
	cp modloader/VERSION $(ML_DIR)/VERSION && cp modloader/core/LICENSE $(ML_DIR)/LICENSE-modtopia.txt
$(ML_DIR)/libceus-modloader.so: $(ML_OBJ)
	@mkdir -p $(ML_DIR)
	$(CC) -shared -fuse-ld=lld -Wl,-z,defs -o $@.tmp $^ -lpthread -ldl -lm && mv -f $@.tmp $@
	cp modloader/VERSION $(ML_DIR)/VERSION && cp modloader/core/LICENSE $(ML_DIR)/LICENSE-modtopia.txt
modloader: $(MODLOADER)

$(B)/obj/%.o: $(GEN)/%.c runtime/cpu.h runtime/simd.h runtime/simd_fp.h
	@mkdir -p $(dir $@)
	@$(CC) $(GENFLAGS) -c $< -o $@

$(B)/obj/tools/gamelib_entry.o: tools/gamelib_entry.c $(GAMELIB_SRCS) $(wildcard $(GEN)/main/main_build_id.txt)
	@mkdir -p $(dir $@)
	$(CC) $(GENFLAGS) -DGAMELIB_ID='"$(GAMELIB_FULL_ID)"' -c $< -o $@
$(B)/rt/gamelib.o: $(GAMELIB_SRCS)
$(B)/rt/gamelib.o: RTFLAGS += -DGAMELIB_ID='"$(GAMELIB_ID)"'
# the start screen's build of it (runtime/gamebuild.c) uses the same flags
$(B)/rt/gamebuild.o: $(GAMELIB_SRCS) $(GAMELIB_BASE_SRCS) Makefile
$(B)/rt/gamebuild.o: RTFLAGS += -DGAMELIB_ID='"$(GAMELIB_ID)"' -DGAMELIB_BASE_ID='"$(GAMELIB_BASE_ID)"' \
                                -DGAMELIB_CFLAGS='"$(strip $(filter-out -Iruntime,$(GENFLAGS)))"' \
                                -DGAMELIB_SHARED='"$(GAMELIB_SHARED)"'

$(B)/rt/%.o: runtime/%.c $(RT_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(RTFLAGS) -c $< -o $@

# Embedded remaster settings and shader sources. All desktop packages use this runtime.
REMASTER_SHADERS := $(wildcard runtime/remaster/shaders/*.glsl)
$(B)/inc/remaster_shaders.inc: runtime/remaster/shaders $(REMASTER_SHADERS) tools/file_to_c_string.py
	$(PYTHON) tools/file_to_c_string.py fsr2 $@ $(REMASTER_SHADERS)
$(B)/inc/remaster_areas.inc: runtime/remaster/areas.ini tools/file_to_c_string.py
	$(PYTHON) tools/file_to_c_string.py variants $< $@
$(B)/inc/remaster_grass.inc: runtime/remaster/grass.ini tools/file_to_c_string.py
	$(PYTHON) tools/file_to_c_string.py variants $< $@
$(B)/inc/remaster_leaf.inc: runtime/remaster/grass_leaf.r8 tools/file_to_c_string.py
	$(PYTHON) tools/file_to_c_string.py words $< $@
$(B)/rt/remaster/remaster_leaf.o: $(B)/inc/remaster_leaf.inc
$(B)/rt/remaster/remaster_leaf.o: RTFLAGS += -I$(B)/inc
$(B)/rt/remaster/remaster_shaders.o: $(B)/inc/remaster_areas.inc $(B)/inc/remaster_grass.inc $(B)/inc/remaster_shaders.inc
$(B)/rt/remaster/remaster_shaders.o: RTFLAGS += -I$(B)/inc
$(filter $(B)/rt/remaster/%,$(RT_OBJ)) $(B)/rt/main.o $(B)/rt/nvn/vulkan/exec.o $(B)/rt/nvn/vulkan/shaders.o: runtime/remaster/remaster.h runtime/remaster/remaster_grass.h runtime/remaster/remaster_ground.h
$(B)/rt/nvn/vulkan/exec.o: runtime/remaster/grass_tuft.h
$(B)/rt/nvn/vulkan/exec.o: runtime/nvn/vulkan/depth_clamp.h
$(B)/rt/hle/widescreen.o: runtime/hle/widescreen_ui.h
$(B)/rt/nvn/vulkan/exec.o: runtime/nvn/vulkan/particles.inc
$(B)/rt/nvn/vulkan/exec.o $(B)/rt/remaster/remaster_particles.o $(B)/rt/remaster/remaster_scene.o: runtime/remaster/remaster_particles.h
$(B)/rt/nvn/vulkan/exec.o: runtime/nvn/vulkan/undergrowth.inc runtime/nvn/vulkan/lawn.inc runtime/nvn/vulkan/debris.inc runtime/nvn/vulkan/falling.inc
$(B)/rt/remaster/remaster_undergrowth.o $(B)/rt/remaster/remaster_lawn.o: runtime/remaster/remaster_tree_density.h
$(B)/rt/remaster/remaster_lawn.o $(B)/rt/remaster/remaster_shaders.o $(B)/rt/remaster/remaster_config.o $(B)/rt/nvn/vulkan/exec.o: runtime/remaster/remaster_lawn.h
$(B)/rt/remaster/remaster_undergrowth.o $(B)/rt/nvn/vulkan/exec.o: runtime/remaster/remaster_undergrowth.h
$(B)/rt/settings.o $(B)/rt/ceus_settings_rows.o: runtime/remaster/remaster_mesh.h
$(B)/rt/nvn/vulkan/exec.o: runtime/nvn/vulkan/vegetation.inc runtime/remaster/remaster_flowers.h
$(B)/rt/nvn/vulkan/exec.o: runtime/nvn/vulkan/flowers.inc runtime/remaster/remaster_flower_mesh.h
$(B)/rt/remaster/remaster_particles.o: runtime/remaster/remaster_flowers.h
$(B)/rt/remaster/remaster_trees.o: runtime/remaster/remaster_tree_draws.inc
# The seeded trees must come out the same on every PC: no fused multiply-add in the generator.
TREEGEN_OBJ := $(filter $(B)/rt/remaster/remaster_treegen%,$(RT_OBJ))
$(TREEGEN_OBJ): RTFLAGS += -ffp-contract=off
$(TREEGEN_OBJ): runtime/remaster/remaster_treegen_tree.h runtime/remaster/remaster_treegen_num.h
$(TREEGEN_OBJ) $(B)/rt/remaster/remaster_tree_variety.o $(B)/rt/remaster/remaster_particles.o $(B)/rt/nvn/vulkan/exec.o $(B)/rt/services/fs.o: runtime/remaster/remaster_treegen.h runtime/remaster/remaster_tree_variety.h runtime/remaster/remaster_tree_density.h
$(B)/rt/services/fs.o: runtime/services/tree_archive.inc runtime/remaster/remaster_tree_density.h runtime/remaster/remaster_trees.h
$(B)/rt/remaster/remaster_tree_density.o $(B)/rt/remaster/remaster_tree_generate.o: runtime/remaster/remaster_tree_density.h
$(B)/rt/remaster/remaster_tree_generate.o: runtime/remaster/remaster_tree_sites.inc
$(filter $(B)/rt/remaster/%,$(RT_OBJ)) $(B)/rt/nvn/vulkan/exec.o $(B)/rt/nvn/vulkan/shaders.o: runtime/remaster/remaster_mesh.h runtime/remaster/remaster_trees.h
$(B)/rt/nvn/vulkan/exec.o $(B)/rt/hle/light_values.o $(B)/rt/ceus_settings_rows.o: runtime/hle/light_values.h
$(B)/rt/nvn/vulkan/exec.o: runtime/nvn/vulkan/light.inc

# Packaging scripts check for missing assets even on an incremental build.
.PHONY: remaster-check
remaster-check: $(B)/inc/remaster_areas.inc $(B)/inc/remaster_grass.inc $(B)/inc/remaster_shaders.inc $(B)/inc/remaster_leaf.inc
	@test -s $(B)/inc/remaster_leaf.inc
	@grep -Fq '[default]' $(B)/inc/remaster_grass.inc
	@grep -Fq '[default]' $(B)/inc/remaster_areas.inc
	@grep -Fq '"common.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"water.frag.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"grass_common.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"grass.vert.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"grass.frag.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"lawn.vert.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"lawn.frag.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"ground.frag.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"ground_common.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"rock.vert.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"rock.frag.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"particles.vert.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"particles.frag.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"light_common.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"light_sun.frag.glsl"' $(B)/inc/remaster_shaders.inc
	@grep -Fq '"light_look.frag.glsl"' $(B)/inc/remaster_shaders.inc

# SMAA (third_party/smaa, MIT): the reference shader as a C string for runtime/nvn/smaa_data.c (both backends build
# their passes from it); the non-ASCII bytes in its comments become '?', and its CRLF line ends plain LF (a CR left in
# the string literals ends them early on macOS clang)
$(B)/inc/smaa_hlsl.inc: third_party/smaa/SMAA.hlsl tools/file_to_c_string.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/file_to_c_string.py smaa $< $@
$(B)/rt/nvn/smaa_data.o: $(B)/inc/smaa_hlsl.inc
$(B)/rt/nvn/smaa_data.o: RTFLAGS += -I$(B)/inc -Ithird_party/smaa/Textures

# AMD FSR 2 (third_party/fsr2, MIT): its API and Vulkan backend, and its GLSL shaders as {name, text} pairs for
# runtime/nvn/vulkan/fsr2_shaders.cpp (compiled at run time with shaderc: no precompiled permutations)
FSR2_SHADERS := $(wildcard third_party/fsr2/shaders/*.h third_party/fsr2/shaders/*.glsl)
$(B)/inc/fsr2_shaders.inc: $(FSR2_SHADERS) tools/file_to_c_string.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/file_to_c_string.py fsr2 $@ $(FSR2_SHADERS)
$(B)/rt/nvn/vulkan/fsr2_shaders.o: $(B)/inc/fsr2_shaders.inc
$(B)/rt/nvn/vulkan/fsr2_shaders.o: CXXFLAGS += -I$(B)/inc
FSR2_OBJ := $(B)/fsr2/ffx_fsr2.o $(B)/fsr2/ffx_assert.o $(B)/fsr2/vk/ffx_fsr2_vk.o
# (FFX_GCC: FidelityFX's own switch for an empty FFX_API - without it every API function is __declspec(dllexport),
# which only Windows' clang accepts; Linux: "'__declspec' attributes are not enabled")
ifeq ($(PLATFORM),linux)
$(FSR2_OBJ) $(B)/rt/nvn/vulkan/fsr2.o $(B)/rt/nvn/vulkan/fsr2_shaders.o: CXXFLAGS += -DFFX_GCC
endif
$(B)/fsr2/%.o: third_party/fsr2/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -Wno-absolute-value -c $< -o $@

# AMD FSR 3.1's upscaler (third_party/fidelityfx-fsr3: FidelityFX SDK v1.1.4, MIT): its API, the SDK's Vulkan backend,
# and its GLSL shaders for runtime/nvn/vulkan/fsr3_shaders.cpp (compiled at run time with shaderc, as FSR 2's). Next to
# FSR 2 in one program: the five functions both SDKs name alike are renamed on this side.
FSR3 := third_party/fidelityfx-fsr3
FSR3_SHADERS := $(wildcard $(FSR3)/src/backends/vk/shaders/fsr3upscaler/*.glsl $(FSR3)/include/FidelityFX/gpu/*.h \
                $(FSR3)/include/FidelityFX/gpu/fsr3upscaler/*.h $(FSR3)/include/FidelityFX/gpu/spd/*.h $(FSR3)/include/FidelityFX/gpu/fsr1/*.h)
$(B)/inc/fsr3_shaders.inc: $(FSR3_SHADERS) tools/file_to_c_string.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/file_to_c_string.py fsr2 $@ $(FSR3_SHADERS)
FSR3_FLAGS := -I$(FSR3)/include -I$(FSR3)/src/shared -I$(FSR3)/src/backends/shared -I$(FSR3)/src/components/fsr3upscaler \
              -DffxAssertReport=ffx3AssertReport -DffxAssertSetPrintingCallback=ffx3AssertSetPrintingCallback \
              -DffxGetCommandListVK=ffx3GetCommandListVK -DffxGetDeviceVK=ffx3GetDeviceVK \
              -DffxGetSurfaceFormatVK=ffx3GetSurfaceFormatVK -Wno-absolute-value -Wno-unused-variable \
              -DBackendContext_VK=BackendContext3_VK -DfindMemoryTypeIndex=ffx3FindMemoryTypeIndex \
              -DaddBarrier=ffx3AddBarrier -DflushBarriers=ffx3FlushBarriers -DsetVKObjectName=ffx3SetVKObjectName \
              -DgetVKImageUsageFlagsFromResourceUsage=ffx3GetVKImageUsageFlagsFromResourceUsage \
              -DgetVKAccessFlagsFromResourceState=ffx3GetVKAccessFlagsFromResourceState \
              -DgetVKPipelineStageFlagsFromResourceState=ffx3GetVKPipelineStageFlagsFromResourceState \
              -DgetVKImageLayoutFromResourceState=ffx3GetVKImageLayoutFromResourceState \
              -include new -include cmath -include cwchar -Dswprintf_s=swprintf  # (the SDK is written for MSVC)
FSR3_OBJ := $(B)/fsr3/components/fsr3upscaler/ffx_fsr3upscaler.o $(B)/fsr3/backends/vk/ffx_vk.o \
            $(B)/fsr3/shared/ffx_assert.o $(B)/fsr3/shared/ffx_object_management.o $(B)/fsr3/shared/ffx_breadcrumbs_list.o \
            $(B)/fsr3/shared/ffx_message.o
$(B)/fsr3/%.o: $(FSR3)/src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FSR3_FLAGS) -c $< -o $@
$(B)/rt/nvn/vulkan/fsr3_shaders.o: $(B)/inc/fsr3_shaders.inc
$(B)/rt/nvn/vulkan/fsr3_shaders.o $(B)/rt/nvn/vulkan/fsr3.o: CXXFLAGS += -I$(B)/inc $(FSR3_FLAGS)
ifeq ($(PLATFORM),linux)
$(FSR3_OBJ) $(B)/rt/nvn/vulkan/fsr3.o $(B)/rt/nvn/vulkan/fsr3_shaders.o: CXXFLAGS += -DFFX_GCC -include $(FSR3)/ffx_posix_compat.h
endif

# The shader preparation's variant list (runtime/nvn/shader_prep.h: no shader code, hashes and pipeline state only)
# as a C string for runtime/nvn/shader_prep.c
$(B)/inc/shader_variants.inc: runtime/nvn/shader_variants.txt tools/file_to_c_string.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/file_to_c_string.py variants $< $@
$(B)/rt/nvn/shader_prep.o: $(B)/inc/shader_variants.inc
$(B)/rt/nvn/shader_prep.o: RTFLAGS += -I$(B)/inc
# the shader translator's id: part of the shader caches' tag (shader_cache_tag), so a changed translator rebuilds them
TRANSLATOR_SRCS := runtime/nvn/maxwell/translate.c runtime/nvn/maxwell/shader.h
TRANSLATOR_ID := $(shell cat $(TRANSLATOR_SRCS) | (shasum -a 256 2>/dev/null || sha256sum) | cut -c1-12)
$(B)/rt/nvn/shader_prep.o: $(TRANSLATOR_SRCS)
$(B)/rt/nvn/shader_prep.o: RTFLAGS += -DSHADER_TRANSLATOR_ID='"$(TRANSLATOR_ID)"'
$(B)/rt/nvn/maxwell/translate.o: RTFLAGS += -DSHADER_TRANSLATOR_ID='"$(TRANSLATOR_ID)"'  # (its disk cache's stamp)

$(B)/rt/%.o: runtime/%.cpp $(RT_HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(OSFLAGS) -c $< -o $@

$(B)/rt/%.o: runtime/%.m $(RT_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(RTFLAGS) -fobjc-arc -c $< -o $@

# linked to a temp file, then renamed over: a copy of the game still running keeps its (old) file - relinking in
# place gets running copies killed by macOS (code signature of the changed pages). The temp file keeps the real name
# (in a folder of its own): on Windows the import library records the name the game code library loads it by.
$(EXE): $(RT_OBJ) $(BACKEND_OBJ) $(UI_OBJ) $(IMGUI_OBJ) $(if $(filter %vulkan/exec.o,$(BACKEND_OBJ)),$(FSR2_OBJ) $(FSR3_OBJ))
	@mkdir -p $(dir $@)link
	$(CXX) -o $(dir $@)link/$(notdir $@) $^ $(LDFLAGS)
	mv -f $(dir $@)link/$(notdir $@) $@

# its id file (<library>.id) says what it was built from without loading it (runtime/gamelib.c)
$(GAMELIB): $(GEN_OBJ) | $(EXE)
	$(file >$@.rsp,$^)
	$(CC) $(GAMELIB_LDFLAGS) -o $@.tmp @$@.rsp  # (response file: Windows' command line limit, ~1400 objects)
	mv -f $@.tmp $@
	echo $(GAMELIB_FULL_ID) > $@.id

$(B)/rt/ui/%.o: runtime/ui/%.mm $(RT_HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(UIFLAGS) -c $< -o $@

$(B)/imgui/%.o: $(IMGUI)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(B)/imgui/imgui_impl_%.o: $(IMGUI)/backends/imgui_impl_%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(B)/imgui/imgui_impl_metal.o: $(IMGUI)/backends/imgui_impl_metal.mm
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -fobjc-arc -c $< -o $@

# Python: tools/venv (macOS, Linux: bin/python, Windows: Scripts/python.exe)
PY := $(firstword $(wildcard tools/venv/bin/python) $(wildcard tools/venv/Scripts/python.exe))

# EXEFS: the game's exefs folder (another version's: with its own GEN and B)
EXEFS ?= extracted/exefs
gen:
	cd tools && ../$(PY) gen.py sdk ../$(EXEFS)/sdk 0x7008000000 ../$(GEN)/sdk --hle ../runtime/hle/hle_symbols.txt $(GENSIMD)
	cd tools && ../$(PY) gen.py main ../$(EXEFS)/main 0x7000000000 ../$(GEN)/main $(GENSIMD)

gen-objs: $(GEN_OBJ)

# Runtime objects only (no generated code, no link): quick compile check
runtime-objs: $(RT_OBJ) $(BACKEND_OBJ) $(UI_OBJ)

$(B)/rt/platform/windows_rc.o: runtime/platform/windows.rc docs/icon/icon.ico runtime/platform/windows.manifest
	@mkdir -p $(dir $@)
	$(WINDRES) -I docs/icon -I runtime/platform -O coff $< -o $@

VERSION  := $(shell sed -n 's/^\#define CEUS_VERSION "\(.*\)"/\1/p' runtime/ui/launcher.mm)

# macOS: build/Ceus.app, runs on macOS $(APP_MIN)+: the game rebuilt for that in build/mac15 against build/deps
# (`make deps`: SDL3, LGPL FFmpeg, keystone, Python, from pinned sources), the generator helper when built
# (`make rando-helper` after `make deps`), packaged by tools/bundle_macos.sh. No game files or fonts.
APP_MIN  := 15.0
APP_B    := build/mac15
deps:
	MACOS_MIN=$(APP_MIN) tools/build_deps_macos.sh
app:
	@[ -f build/deps/lib/libSDL3.0.dylib ] || { echo "make deps first"; exit 1; }
	$(MAKE) B=$(APP_B) MACOS_MIN=$(APP_MIN) DEPS=$(CURDIR)/build/deps $(APP_B)/ceus
	MACOS_MIN=$(APP_MIN) tools/bundle_macos.sh $(APP_B)/ceus

# macOS release disk image (the .app + an Applications shortcut to drag it onto): build/dist/Ceus-<v>-macOS.dmg
dmg: app
	tools/make_dmg.sh

deps-windows:
	tools/build_deps_windows.sh

# Keep local Windows releases identical to the launcher's update packages.
dist:
	ZIP=1 bash tools/ceus/dist.sh

# Seed generator as a standalone helper, so players need no Python: build/helper/rando-gen/ (rando-gen[.exe] +
# _internal/), frozen by PyInstaller from tools/rando/rando_gen.spec in its own venv (build/rando-venv). Ship the
# rando-gen folder next to the exe (Windows) or as "Ceus.app"/Contents/Resources/rando-gen (runtime/ui/rando_tab.mm
# generator_cmd). PyInstaller only builds for the OS it runs on.
# macOS arm64: the relocatable Python 3.12 and keystone from `make deps` (macOS 11+ / 15+: the helper runs where the
#   app does); without them Homebrew's python@3.12 and keystone (then only on the macOS they were built for). The
#   keystone wheel has no dylib: KEYSTONE_LIB tells rando_gen.spec which one to take.
# Windows x86-64 (untested): from the MSYS2 shell with a python.org CPython 3.12 (MSYS2's Python has no oead wheel),
#   e.g. make rando-helper RANDO_PY="/c/Users/<you>/AppData/Local/Programs/Python/Python312/python.exe"
ifeq ($(PLATFORM),macos)
RANDO_PY  ?= $(firstword $(wildcard build/deps/python/bin/python3.12) python3.12)
export KEYSTONE_LIB ?= $(wildcard $(CURDIR)/build/deps/lib/libkeystone.dylib)
RANDO_VPY := build/rando-venv/bin/python
else
RANDO_PY  ?= py -3.12
RANDO_VPY := build/rando-venv/Scripts/python.exe
endif

rando-helper: build/rando-venv/.ok
	$(if $(filter windows,$(PLATFORM)),USERPROFILE="$$(cygpath -w ~ 2>/dev/null || echo $$HOME)") \
	$(RANDO_VPY) -m PyInstaller --noconfirm --clean --log-level WARN --distpath build/helper --workpath build/pyinstaller \
	    tools/rando/rando_gen.spec
	@du -sh build/helper/rando-gen

# The game code generator, the same way (tools/ceusgen.spec): build/helper/ceusgen/, shipped as ceusgen/ next to the exe or
# in Contents/Resources. The start screen's setup runs it on the player's own game files (runtime/gamebuild.c).
gen-helper: build/rando-venv/.ok build/rando-venv/.gen-ok
	$(if $(filter windows,$(PLATFORM)),USERPROFILE="$$(cygpath -w ~ 2>/dev/null || echo $$HOME)") \
	$(RANDO_VPY) -m PyInstaller --noconfirm --clean --log-level WARN --distpath build/helper --workpath build/pyinstaller \
	    tools/ceusgen.spec
	$(if $(filter windows,$(PLATFORM)),$(RANDO_VPY) tools/pe_no_cfg.py build/helper/ceusgen/ceusgen.exe)
	@du -sh build/helper/ceusgen

build/rando-venv/.gen-ok: build/rando-venv/.ok
	$(RANDO_VPY) -m pip install -q capstone==5.0.9 unicorn==2.1.4 lz4==4.4.5
	touch $@

build/rando-venv/.ok: third_party/LAS-Randomizer/requirements.txt
	$(RANDO_PY) -m venv build/rando-venv
	$(RANDO_VPY) -m pip install -q -r third_party/LAS-Randomizer/requirements.txt pyinstaller==6.22.3
	touch $@

# Linux: build/dist/Ceus-<version>-linux-<arch>.AppImage, built in Ubuntu 22.04 containers (podman) with SDL3, LGPL
# FFmpeg, shaderc and the seed generator helper inside; the Vulkan loader and GPU drivers are the system's.
# `make appimage` (ARCH: this machine's, or aarch64 cross-compiled), `make appimages` both. See docs/linux.md.
appimage:
	tools/linux/appimage.sh $(ARCH)
appimages:
	tools/linux/appimage.sh x86_64
	tools/linux/appimage.sh aarch64
# release check of the x86-64 AppImage: start screen, into the game, warps to the overworld and every dungeon
smoketest:
	tools/linux/smoketest.sh

.PHONY: dmg all modloader gen gen-helper gen-objs runtime-objs deps deps-windows app dist rando-helper appimage appimages smoketest

build/test_shaders: tools/test_shaders.m runtime/nvn/maxwell/translate.c runtime/nvn/maxwell/shader.h
	clang -O1 -fobjc-arc -framework Metal -framework Foundation -o $@ tools/test_shaders.m runtime/nvn/maxwell/translate.c
