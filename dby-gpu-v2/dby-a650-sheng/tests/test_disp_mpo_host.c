/*
 * test_disp_mpo_host.c - Host Unit Tests for SM8250 DPU 6.0 (DBY-W09 1600x2560)
 *                        Multi-Plane Overlay (MPO3) & Independent Dual-LM Engine
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "../src/disp_mpo.h"
#include "../src/disp_rotate.h"

static int g_Fail = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_Fail++; \
    } \
} while (0)

#define MOCK_MAX_WRITES 2048U

typedef struct _MOCK_WRITE {
    uint32_t off;
    uint32_t val;
} MOCK_WRITE;

typedef struct _MOCK_MDP {
    uint32_t   write_cnt;
    MOCK_WRITE writes[MOCK_MAX_WRITES];
    int        dp_pipe_touched;
    int        dma_vig_only_touched;
    int        qseed4_only_touched;
} MOCK_MDP;

static uint32_t mock_rd32(void *ctx, uint32_t off)
{
    MOCK_MDP *m = (MOCK_MDP *)ctx;
    for (int i = (int)m->write_cnt - 1; i >= 0; i--) {
        if (m->writes[i].off == off) return m->writes[i].val;
    }
    return 0U;
}

static void mock_wr32(void *ctx, uint32_t off, uint32_t val)
{
    MOCK_MDP *m = (MOCK_MDP *)ctx;
    /* Guard: Target 0 MUST NEVER touch VIG2/VIG3 (0x8000..0xBFFF) or LM2/LM3 (0x46000..0x47FFF) */
    if ((off >= 0x08000U && off < 0x0C000U) ||
        (off >= 0x46000U && off < 0x48000U)) {
        m->dp_pipe_touched = 1;
    }
    /* Guard: DMA0..3 SSPPs (0x24000..0x2BFFF) have NO QSEED/CSC10 (>= 0x344) */
    if (off >= 0x24000U && off < 0x2C000U) {
        if ((off & 0x1FFFU) >= 0x344U) m->dma_vig_only_touched = 1;
    }
    /* Guard: DPU 6.0 QSEED3L MUST NOT write QSEED4-only DE/LUT registers (0xA24..0xA3C, 0xA4C, 0xA60, 0xB00..0xDFF) */
    if (off >= 0x04000U && off < 0x08000U) {
        uint32_t rel = off & 0x1FFFU;
        if ((rel >= 0xA24U && rel <= 0xA3CU) || rel == 0xA4CU || rel == 0xA60U ||
            (rel >= 0xB00U && rel < 0xE00U)) {
            m->qseed4_only_touched = 1;
        }
    }
    if (m->write_cnt < MOCK_MAX_WRITES) {
        m->writes[m->write_cnt].off = off;
        m->writes[m->write_cnt].val = val;
        m->write_cnt++;
    }
}

static int mock_find_last(const MOCK_MDP *m, uint32_t off, uint32_t *out_val)
{
    for (int i = (int)m->write_cnt - 1; i >= 0; i--) {
        if (m->writes[i].off == off) {
            if (out_val) *out_val = m->writes[i].val;
            return 1;
        }
    }
    return 0;
}

static A740_MPO_PLANE_IN make_rgb_plane(
    uint32_t layer, uint32_t fmt, uint32_t alpha,
    int32_t x, int32_t y, int32_t w, int32_t h, uint32_t iova)
{
    A740_MPO_PLANE_IN p;
    memset(&p, 0, sizeof(p));
    p.enabled     = 1U;
    p.layer_index = layer;
    p.format      = fmt;
    p.alpha_blend = alpha;
    p.rotation    = 1U;
    p.color_space = A740_CS_RGB_FULL_G22_P709;
    p.src_r       = w;
    p.src_b       = h;
    p.dst_l       = x;
    p.dst_t       = y;
    p.dst_r       = x + w;
    p.dst_b       = y + h;
    p.surf_w      = (uint32_t)w;
    p.surf_h      = (uint32_t)h;
    p.pitch_bytes = (uint32_t)w * 4U;
    p.bo_size     = (uint64_t)p.pitch_bytes * (uint64_t)h;
    p.iova_base   = iova;
    return p;
}

static void test_dpu6_single_plane_fullscreen(void)
{
    A740_MPO_PLANE_IN in = make_rgb_plane(0U, A740_MPO_FMT_X8R8G8B8, 0U, 0, 0, 1600, 2560, 0x40000000U);
    A740_MPO_FRAME_PLAN plan;
    MOCK_MDP mdp;
    A740_MPO_HW_IO io = { &mdp, mock_rd32, mock_wr32, NULL, 0U };
    A740_MPO_COMMIT_RESULT res;
    uint32_t v = 0U;

    memset(&mdp, 0, sizeof(mdp));
    CHECK(DPU9_MPO_CTL0_OFF == 0x01000U);
    CHECK(DPU9_MPO_MAX_PLANES == 3U && DPU9_MPO_MAX_HW_PIPES == 6U);
    CHECK(a740_mpo_plan_frame(&in, 1U, 1600U, 2560U, 1U, 0U, 0U, 1U, &plan, NULL) == 1);
    CHECK(plan.stage_count == 1U && plan.pipe_count == 2U);
    /* Independent Dual-LM with SPLIT_LEFT_RIGHT: VIG0 -> LM0 out_x=0..800, VIG1 -> LM1 global out_x=800..1600 */
    CHECK(plan.pipes[0].pipe_id == A740_PIPE_VIG0 && plan.pipes[0].src_x == 0U && plan.pipes[0].out_x == 0U && plan.pipes[0].out_w == 800U);
    CHECK(plan.pipes[1].pipe_id == A740_PIPE_VIG1 && plan.pipes[1].src_x == 800U && plan.pipes[1].out_x == 800U && plan.pipes[1].out_w == 800U);
    CHECK(plan.ctl_layer_lm0[0] == (DPU9_MPO_CTL_BORDER_OUT | (2U << 0)));
    CHECK(plan.ctl_layer_lm1[0] == (DPU9_MPO_CTL_BORDER_OUT | (2U << 3)));

    a740_mpo_commit_plan(&io, &plan, NULL, 0U, 0U, &res);
    CHECK(mdp.dp_pipe_touched == 0 && mdp.dma_vig_only_touched == 0 && mdp.qseed4_only_touched == 0);
    CHECK(res.full_reconfig == 1U && res.fast_iflip == 0U);
    CHECK(mock_find_last(&mdp, DPU9_MPO_LM0_OFF + DPU9_MPO_LM_OP_MODE, &v) && v == (1U << 1));
    CHECK(mock_find_last(&mdp, DPU9_MPO_LM1_OFF + DPU9_MPO_LM_OP_MODE, &v) && v == ((1U << 31) | (1U << 1))); /* forced BIT(31)=1 */
    CHECK(!mock_find_last(&mdp, DPU9_MPO_CTL0_OFF + DPU9_MPO_CTL_FETCH_PIPE_ACT, &v)); /* skipped when write_fetch_pipe_active==0 */
    CHECK(mock_find_last(&mdp, DPU9_MPO_CTL0_OFF + DPU9_MPO_CTL_FLUSH, &v) &&
          v == (DPU9_MPO_FLUSH_VIG0 | DPU9_MPO_FLUSH_VIG1 | DPU9_MPO_FLUSH_LM0 | DPU9_MPO_FLUSH_LM1 | DPU9_MPO_FLUSH_CTL));
}

static void test_dpu6_three_planes_and_iflip(void)
{
    A740_MPO_PLANE_IN planes[3];
    A740_MPO_FRAME_PLAN plan1, plan2, plan3;
    MOCK_MDP mdp;
    A740_MPO_HW_IO io = { &mdp, mock_rd32, mock_wr32, NULL, 0U };
    A740_MPO_COMMIT_RESULT res;

    /* Layer 0 (top): Pure right overlay [900..1500) -> DMA3 on LM1 global out_x=900 */
    planes[0] = make_rgb_plane(0U, A740_MPO_FMT_A8R8G8B8, 1U, 900, 100, 600, 400, 0x41000000U);
    /* Layer 1 (mid): Cross-seam window [500..1100) -> DMA0 on LM0 [500..800) + DMA1 on LM1 global [800..1100) */
    planes[1] = make_rgb_plane(1U, A740_MPO_FMT_A8R8G8B8, 1U, 500, 200, 600, 800, 0x42000000U);
    /* Layer 2 (bot): Full-screen desktop [0..1600) -> VIG0+VIG1 */
    planes[2] = make_rgb_plane(2U, A740_MPO_FMT_X8R8G8B8, 0U,   0,   0, 1600, 2560, 0x43000000U);

    CHECK(a740_mpo_plan_frame(planes, 3U, 1600U, 2560U, 1U, 0U, 0U, 1U, &plan1, NULL) == 1);
    CHECK(plan1.stage_count == 3U && plan1.pipe_count == 5U);
    CHECK(plan1.pipes[2].pipe_id == A740_PIPE_DMA0 && plan1.pipes[2].out_x == 500U && plan1.pipes[2].out_w == 300U);
    CHECK(plan1.pipes[3].pipe_id == A740_PIPE_DMA1 && plan1.pipes[3].out_x == 800U && plan1.pipes[3].out_w == 300U);
    CHECK(plan1.pipes[4].pipe_id == A740_PIPE_DMA3 && plan1.pipes[4].out_x == 900U && plan1.pipes[4].out_w == 600U);
    /* DMA3 at stage 2 (mix=4) on LM1 -> CTL_LAYER_EXT2_LM1 shift 4 */
    CHECK(plan1.ctl_layer_lm1[2] == (4U << 4));
    CHECK(plan1.ctl_layer_lm0[2] == 0U);

    memset(&mdp, 0, sizeof(mdp));
    a740_mpo_commit_plan(&io, &plan1, NULL, 0U, 0U, &res);
    CHECK(mdp.dp_pipe_touched == 0 && mdp.dma_vig_only_touched == 0 && mdp.qseed4_only_touched == 0);
    CHECK(res.full_reconfig == 1U);

    /* Fast iFlip on Layer 0 only -> 3 writes (SRC0_ADDR + YSTRIDE0 + CTL_FLUSH) */
    planes[0].iova_base = 0x45000000U;
    CHECK(a740_mpo_plan_frame(planes, 3U, 1600U, 2560U, 1U, 0U, 0U, 1U, &plan2, NULL) == 1);
    memset(&mdp, 0, sizeof(mdp));
    a740_mpo_commit_plan(&io, &plan2, &plan1, 0U, 0U, &res);
    CHECK(res.fast_iflip == 1U && res.full_reconfig == 0U);
    CHECK(mdp.write_cnt == 3U && res.flush_written == DPU9_MPO_FLUSH_DMA3);
    CHECK(res.layer_flushed_mask == (1U << 0));

    /* Reject 4 planes on DPU 6.0 */
    A740_MPO_PLANE_IN four[4];
    for (uint32_t i = 0; i < 4; i++) four[i] = make_rgb_plane(i, A740_MPO_FMT_X8R8G8B8, 0U, 0, 0, 400, 400, 0x40000000U);
    CHECK(a740_mpo_plan_frame(four, 4U, 1600U, 2560U, 1U, 0U, 0U, 1U, &plan3, NULL) == 0);
}

static void test_dpu6_nv12_qseed3l_seam_phase(void)
{
    A740_MPO_PLANE_IN p;
    A740_MPO_FRAME_PLAN plan;
    MOCK_MDP mdp;
    A740_MPO_HW_IO io = { &mdp, mock_rd32, mock_wr32, NULL, 0U };

    memset(&p, 0, sizeof(p));
    p.enabled = 1U; p.layer_index = 0U; p.format = A740_MPO_FMT_NV12;
    p.rotation = 1U; p.color_space = A740_CS_YCBCR_STUDIO_P709;
    p.src_r = 1280; p.src_b = 720;
    p.dst_l = 100; p.dst_t = 200; p.dst_r = 1500; p.dst_b = 1100; /* 1400x900 across seam x=800 */
    p.surf_w = 1280U; p.surf_h = 720U; p.pitch_bytes = 1280U;
    p.bo_size = 1280ULL * 720ULL * 3ULL / 2ULL; p.iova_base = 0x50000000U;

    CHECK(a740_mpo_plan_frame(&p, 1U, 1600U, 2560U, 1U, 0U, 0U, 1U, &plan, NULL) == 1);
    CHECK(plan.pipe_count == 2U);
    CHECK(plan.pipes[0].pipe_id == A740_PIPE_VIG0 && plan.pipes[0].scaler_en == 1U && plan.pipes[0].csc_mode == A740_CSC_709L);
    CHECK(plan.pipes[1].pipe_id == A740_PIPE_VIG1 && plan.pipes[1].out_x == 800U && plan.pipes[1].pe_c0_lr == 1U);
    CHECK(plan.pipes[0].pe_c0_lr == (1U << 16));

    memset(&mdp, 0, sizeof(mdp));
    a740_mpo_commit_plan(&io, &plan, NULL, 0U, 0U, NULL);
    CHECK(mdp.dp_pipe_touched == 0 && mdp.dma_vig_only_touched == 0 && mdp.qseed4_only_touched == 0);
}

static void test_dpu6_single_plane_revert_helper(void)
{
    A740_MPO_FRAME_PLAN sp;
    a740_mpo_build_single_plane_plan(1600U, 2560U, A740_MPO_FMT_X8R8G8B8, 1600U * 4U, 0x9C000000U, 1U, &sp);
    CHECK(sp.valid == 1U && sp.pipe_count == 2U);
    CHECK(sp.pipes[0].pipe_id == A740_PIPE_VIG0 && sp.pipes[0].out_x == 0U && sp.pipes[0].src_x == 0U);
    CHECK(sp.pipes[1].pipe_id == A740_PIPE_VIG1 && sp.pipes[1].out_x == 800U && sp.pipes[1].src_x == 800U);
    CHECK(sp.ctl_layer_lm0[0] == (DPU9_MPO_CTL_BORDER_OUT | (2U << 0)));
    CHECK(sp.ctl_layer_lm1[0] == (DPU9_MPO_CTL_BORDER_OUT | (2U << 3)));
}

int main(void)
{
    test_dpu6_single_plane_fullscreen();
    test_dpu6_three_planes_and_iflip();
    test_dpu6_nv12_qseed3l_seam_phase();
    test_dpu6_single_plane_revert_helper();
    if (g_Fail != 0) {
        fprintf(stderr, "FAILED %d checks\n", g_Fail);
        return 1;
    }
    printf("ALL SM8250 DPU 6.0 MPO3 HOST TESTS PASSED!\n");
    return 0;
}
