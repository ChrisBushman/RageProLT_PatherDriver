/* tests/packets_test.c - host test of the packet-stream submit: the "direct" emitter against the old decode, and rage_packets_build against rage_batch_ok.
 * cc -O2 -Icommon -o packets_test tests/packets_test.c common/mach64_emit.c */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "mach64_emit.h"
#include "rage_vram.h"
#include "rage_guard.h"

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (!(cond)) { fails++; printf("FAIL  %s\n", name); } } while (0)
static uint32_t rnd(void) { static uint32_t s = 7; s = s * 1103515245u + 12345u; return (s >> 16) | (s << 16); }

int main(void)
{
    static uint32_t ob[4096], db[4096], out[4096], op[8192], dp[8192], in[4096]; static struct rage_texuse u;
    int it, i, k, mism = 0, refused = 0, outdiff = 0, recbad = 0;
    for (it = 0; it < 20000; it++) {
        m64_state st; m64_cmdbuf a, d; m64_vertex v[3]; uint32_t np = 0, ndp, j, tfmt = 0, tfmt2 = 0, have = 0, rec[13], n2;
        for (i = 0; i < (int)(sizeof st / 4); i++) ((uint32_t *)&st)[i] = rnd();
        st.textured = it & 1; st.multitex = (it >> 1) & 1; st.tex_mip = (it % 5) == 0; st.stipple = (it >> 2) & 1; st.tex_fmt = (it % 7) ? 4u : 2u; st.tex2_fmt = 4; st.ci_key = (it % 11) ? -1 : 3;
        st.tex_size_pitch = (st.tex_size_pitch & ~0xf0u) | ((rnd() % 11u) << 4);
        st.tex_0_off = (rnd() % 0x10000u) * 8u; st.tex2_off = (rnd() % 0x10000u) * 8u; for (i = 0; i < 12; i++) st.tex_mip_off[i] = (rnd() % 0x10000u) * 8u;
        m64_cb_init(&a, ob, 4096); m64_cb_init(&d, db, 4096); d.direct = 1; a.multitex = d.multitex = st.textured && st.multitex;
        memset(v, 0, sizeof v); for (i = 0; i < 3; i++) { v[i].s = rnd(); v[i].t = rnd(); v[i].argb = rnd(); v[i].x_y = ((int)(rnd() % 1000u) << 18) | (int)(rnd() % 1000u * 4u); }
        m64_emit_state(&a, &st); m64_emit_state(&d, &st); if (it % 3 == 0 && st.textured) { st.tex_0_off += 8; m64_emit_texoff(&a, &st); m64_emit_texoff(&d, &st); }
        m64_emit_triangle(&a, &v[0], &v[1], &v[2]); m64_emit_triangle(&d, &v[0], &v[1], &v[2]);
        /* the old routing (rage_backend.c): what reaches the kernel as pairs, and what goes in the records */
        { size_t p = 0; while (p < a.n) { uint32_t h = a.buf[p++], idx = h & 0x1ffu, cnt = ((h >> 16) & 0x3ffu) + 1u, reg = (idx & 0x100u) ? ((idx & 0xffu) << 2) : (0x400u + (idx << 2));
            for (k = 0; k < (int)cnt; k++, reg += 4) { uint32_t val = a.buf[p++];
                if (reg == MACH64_DP_PIX_WIDTH) { if (val >> 28) tfmt = val >> 28; if ((val >> 4) & 0xfu) tfmt2 = (val >> 4) & 0xfu; continue; }
                if (reg >= MACH64_TEX_0_OFF && reg <= MACH64_TEX_0_OFF + 40u) { rec[(reg - MACH64_TEX_0_OFF) >> 2] = val; have |= 1u << ((reg - MACH64_TEX_0_OFF) >> 2); }
                else if (reg == MACH64_SECONDARY_TEX_OFF) { rec[11] = val; have |= 1u << 11; continue; }
                else if (reg == MACH64_CI_SEED_PSEUDO) { if (val) { rec[12] = val; have |= 1u << 12; } continue; }
                else if (reg == MACH64_DST_OFF_PITCH || reg == MACH64_Z_OFF_PITCH || reg == MACH64_SC_LEFT_RIGHT || reg == MACH64_SC_TOP_BOTTOM || reg == MACH64_SRC_CNTL) continue;
                op[2 * np] = reg; op[2 * np + 1] = val; np++; } } }
        ndp = rage_packets_to_pairs(d.buf, (uint32_t)d.n, dp, 4096);
        if (ndp != np || memcmp(dp, op, np * 8u)) mism++;
        if (tfmt != d.tfmt || tfmt2 != d.tfmt2 || have != d.have) recbad++; else for (j = 0; j < 13; j++) if ((have & (1u << j)) && rec[j] != d.rec[j]) recbad++;
        /* kernel: same verdict as the pair check, same words out (Z_CNTL aside) */
        n2 = (uint32_t)d.n;
        if (rage_packets_build(d.buf, n2, out, 1, &u) != rage_batch_ok(dp, ndp)) refused++;
        else if (rage_batch_ok(dp, ndp) && memcmp(out, d.buf, n2 * 4u)) outdiff++;
    }
    CHECK("direct emitter reaches the kernel with the same register writes as the old decode", !mism);
    CHECK("direct emitter notes the same formats and texture records", !recbad);
    CHECK("packet check gives the pair check's verdict", !refused);
    CHECK("accepted streams are written unchanged", !outdiff);
    /* malformed and forbidden streams */
    memset(out, 0, sizeof out);
    in[0] = MACH64_ADRINDEX(MACH64_SC_LEFT_RIGHT); in[1] = 0; CHECK("kernel register refused", !rage_packets_build(in, 2, out, 1, &u));
    in[0] = MACH64_ADRINDEX(MACH64_SRC_CNTL); CHECK("SRC_CNTL refused", !rage_packets_build(in, 2, out, 1, &u));
    in[0] = MACH64_ADRINDEX(MACH64_Z_CNTL) | 0x0200u; CHECK("stray header bit refused", !rage_packets_build(in, 2, out, 1, &u));
    in[0] = MACH64_ADRINDEX(MACH64_Z_CNTL) | 0x80000000u; CHECK("high header bit refused", !rage_packets_build(in, 2, out, 1, &u));
    in[0] = MACH64_ADRINDEX(MACH64_Z_CNTL) | (5u << 16); CHECK("run past the stream refused", !rage_packets_build(in, 2, out, 1, &u));
    CHECK("header alone refused", !rage_packets_build(in, 1, out, 1, &u));
    in[0] = 0x1ffu | (1u << 16); in[1] = in[2] = 0; CHECK("run leaving its block refused", !rage_packets_build(in, 3, out, 1, &u));
    in[0] = MACH64_ADRINDEX(MACH64_Z_CNTL); in[1] = 0x1234u; CHECK("z_ok 0 clears Z_CNTL", rage_packets_build(in, 2, out, 0, &u) && out[1] == 0);
    CHECK("z_ok 1 keeps it", rage_packets_build(in, 2, out, 1, &u) && out[1] == 0x1234u);
    /* random garbage never gets a forbidden register through */
    { int bad = 0; for (it = 0; it < 200000; it++) { uint32_t n = 2 + rnd() % 8u, np; for (i = 0; i < (int)n; i++) in[i] = rnd() & ((it & 1) ? 0x000701ffu : 0xffffffffu);
          if (rage_packets_build(in, n, out, 1, &u)) { np = rage_packets_to_pairs(in, n, dp, 64); if (!np || !rage_batch_ok(dp, np)) bad++; } }
      CHECK("fuzz: everything accepted passes the pair check", !bad); }
    printf("packets_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
