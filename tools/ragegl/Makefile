# Build on the Panther host: make -C tools/ragegl
CFLAGS ?= -O2 -Wall -I../../common
BUNDLE_SRC = ../../gldriver/gld_core.c ../../gldriver/gld_context.c ../../gldriver/gld_entry.c ../../gldriver/gld_prims.c ../../gldriver/gld_dispatch.c ../../gldriver/gld_pixelformat.c ../../gldriver/gld_cgs.c ../../gldriver/gld_glue.c ../../gldriver/gld_pixels.c ../../gldriver/gld_texture.c ../../gldriver/gld_stencil.c ../../gldriver/gld_sprites.c ../../gldriver/rage_backend.c ../../common/mach64_emit.c
all: alpha_ramp_cgl alpha_mag_cgl sleep_sim scale_ab default_vsync tear_test cgl_offscreen sleep_probe present_bench aperture_user aperture_bench twod_test twod_bench ga_probe scanshot ragegl_test depth32_test alpha_test alpha16_test ovl_dump ovl_b0 mc_exp mc_batch ovl_b ovl_yuv ovl_off ovl_flip ovl_sweep ovl_blocks ovl_probe ovl_gate fb_layout cursor_guard quad_test fs_test ragegl_bench xfer_test gldcore_test bundle_test gl_suite
ga_probe: ga_probe.c
	cc $(CFLAGS) -o $@ ga_probe.c -framework IOKit -framework CoreFoundation
twod_bench: twod_bench.c ragegl.h
	cc $(CFLAGS) -o $@ twod_bench.c -framework IOKit -framework CoreFoundation
cgl_offscreen: cgl_offscreen.c
	cc -o $@ cgl_offscreen.c -framework ApplicationServices -framework OpenGL
sleep_probe: sleep_probe.c ragegl.h
	cc $(CFLAGS) -o $@ sleep_probe.c -framework IOKit -framework CoreFoundation
present_bench: present_bench.c ragegl.h
	cc $(CFLAGS) -o $@ present_bench.c -framework IOKit -framework CoreFoundation
aperture_user: aperture_user.c ragegl.h
	cc $(CFLAGS) -o $@ aperture_user.c -framework IOKit -framework CoreFoundation
aperture_bench: aperture_bench.c ragegl.h
	cc $(CFLAGS) -o $@ aperture_bench.c -framework IOKit -framework CoreFoundation
twod_test: twod_test.c ragegl.h
	cc $(CFLAGS) -o $@ twod_test.c -framework IOKit -framework CoreFoundation
ragegl_test: ragegl_test.c ragegl.h
	cc $(CFLAGS) -o $@ ragegl_test.c -framework IOKit -framework CoreFoundation
depth32_test: depth32_test.c ragegl.h
	cc $(CFLAGS) -o $@ depth32_test.c -framework IOKit -framework CoreFoundation
alpha_test: alpha_test.c ragegl.h
	cc $(CFLAGS) -o $@ alpha_test.c -framework IOKit -framework CoreFoundation
alpha16_test: alpha16_test.c ragegl.h
	cc $(CFLAGS) -o $@ alpha16_test.c -framework IOKit -framework CoreFoundation
ovl_dump: ovl_dump.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_dump.c -framework IOKit -framework CoreFoundation
mc_exp: mc_exp.c ragegl.h
	cc $(CFLAGS) -o $@ mc_exp.c -framework IOKit -framework CoreFoundation
ovl_b0: ovl_b0.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_b0.c -framework IOKit -framework CoreFoundation
ovl_b: ovl_b.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_b.c -framework IOKit -framework CoreFoundation
ovl_flip: ovl_flip.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_flip.c -framework IOKit -framework CoreFoundation
ovl_sweep: ovl_sweep.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_sweep.c -framework IOKit -framework CoreFoundation
ovl_yuv: ovl_yuv.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_yuv.c -framework IOKit -framework CoreFoundation
ovl_blocks: ovl_blocks.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_blocks.c -framework IOKit -framework CoreFoundation
ovl_probe: ovl_probe.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_probe.c -framework IOKit -framework CoreFoundation
ovl_off: ovl_off.c ragegl.h
	cc $(CFLAGS) -o $@ ovl_off.c -framework IOKit -framework CoreFoundation
quad_test: quad_test.c ragegl.h
	cc $(CFLAGS) -o $@ quad_test.c -framework IOKit -framework CoreFoundation
xfer_test: xfer_test.c ragegl.h
	cc $(CFLAGS) -o $@ xfer_test.c -framework IOKit -framework CoreFoundation
ragegl_bench: ragegl_bench.c ragegl.h
	cc $(CFLAGS) -o $@ ragegl_bench.c -framework IOKit -framework CoreFoundation
gldcore_test: gldcore_test.c ../../gldriver/rage_backend.c ../../gldriver/rage_backend.h ../../common/mach64_emit.c
	cc $(CFLAGS) -I../../gldriver -std=gnu99 -o $@ gldcore_test.c ../../gldriver/rage_backend.c ../../common/mach64_emit.c -framework IOKit -framework CoreFoundation
reclaim_test: reclaim_test.c ../../gldriver/rage_backend.c ../../gldriver/rage_backend.h ../../common/mach64_emit.c ../../common/rage_abi.h
	cc $(CFLAGS) -I../../gldriver -std=gnu99 -o $@ reclaim_test.c ../../gldriver/rage_backend.c ../../common/mach64_emit.c -framework IOKit -framework CoreFoundation
vram_hog: vram_hog.c ../../gldriver/rage_backend.c ../../gldriver/rage_backend.h ../../common/mach64_emit.c ../../common/rage_abi.h
	cc $(CFLAGS) -I../../gldriver -std=gnu99 -o $@ vram_hog.c ../../gldriver/rage_backend.c ../../common/mach64_emit.c -framework IOKit -framework CoreFoundation
reclaim_stress: reclaim_stress.c
	cc -o $@ reclaim_stress.c -framework ApplicationServices -framework OpenGL
bundle_test: bundle_test.c $(BUNDLE_SRC) ../../gldriver/gld.h
	cc $(CFLAGS) -I../../gldriver -std=gnu99 -o $@ bundle_test.c $(BUNDLE_SRC) -framework IOKit -framework CoreFoundation -framework ApplicationServices
fs_test: fs_test.c $(BUNDLE_SRC) ../../gldriver/gld.h ragegl.h
	cc $(CFLAGS) -I../../gldriver -std=gnu99 -o $@ fs_test.c $(BUNDLE_SRC) -framework IOKit -framework CoreFoundation -framework ApplicationServices
cursor_guard: cursor_guard.c
	cc $(CFLAGS) -std=gnu99 -o $@ cursor_guard.c -framework IOKit -framework CoreFoundation
fb_layout: fb_layout.c ragegl.h
	cc $(CFLAGS) -std=gnu99 -o $@ fb_layout.c -framework IOKit -framework CoreFoundation
ovl_gate: ovl_gate.c $(BUNDLE_SRC) ../../gldriver/gld.h ragegl.h
	cc $(CFLAGS) -I../../gldriver -std=gnu99 -o $@ ovl_gate.c $(BUNDLE_SRC) -framework IOKit -framework CoreFoundation -framework ApplicationServices
gl_suite: ../../tests/suite/gl_suite.c $(BUNDLE_SRC) ../../gldriver/gld.h
	cc $(CFLAGS) -I../../gldriver -std=gnu99 -o $@ ../../tests/suite/gl_suite.c $(BUNDLE_SRC) -framework IOKit -framework CoreFoundation -framework ApplicationServices
scanshot: scanshot.c ../../gldriver/rage_backend.c ../../gldriver/rage_backend.h
	cc $(CFLAGS) -I../../gldriver -std=gnu99 -o $@ scanshot.c ../../gldriver/rage_backend.c -framework IOKit -framework CoreFoundation
clean:
	rm -f scanshot ragegl_test depth32_test alpha_test alpha16_test ovl_dump ovl_b0 ovl_b ovl_yuv ovl_off ovl_flip ovl_sweep ovl_blocks ovl_probe ovl_gate fb_layout cursor_guard quad_test fs_test ragegl_bench xfer_test gldcore_test bundle_test gl_suite

tear_test: tear_test.c ragegl.h
	cc $(CFLAGS) -o $@ tear_test.c -framework IOKit -framework CoreFoundation

default_vsync: default_vsync.c ragegl.h
	cc $(CFLAGS) -o $@ default_vsync.c -framework IOKit -framework CoreFoundation

scale_ab: scale_ab.c ragegl.h
	cc $(CFLAGS) -o $@ scale_ab.c -framework IOKit -framework CoreFoundation

sleep_sim: sleep_sim.c ragegl.h
	cc $(CFLAGS) -o $@ sleep_sim.c -framework IOKit -framework CoreFoundation
mc_batch: mc_batch.c ragegl.h
	cc $(CFLAGS) -o $@ mc_batch.c -framework IOKit -framework CoreFoundation
alpha_ramp_cgl: alpha_ramp_cgl.c
	cc -o $@ alpha_ramp_cgl.c -framework ApplicationServices -framework OpenGL
alpha_mag_cgl: alpha_mag_cgl.c
	cc -o $@ alpha_mag_cgl.c -framework ApplicationServices -framework OpenGL
qe_layer: qe_layer.c
	cc -o $@ qe_layer.c -framework ApplicationServices -framework OpenGL
qe_cycle: qe_cycle.c
	cc -o $@ qe_cycle.c -framework ApplicationServices -framework OpenGL
qe_vp: qe_vp.c
	cc -o $@ qe_vp.c -framework ApplicationServices -framework OpenGL
