#include "irr_ctrl.h"
#include <stddef.h>

#define IRR_SETTLE_MS     (1200U)  /* cho dong bom on dinh truoc khi kiem tra */
#define IRR_DRY_RUN_PCT   (50U)
#define IRR_STALL_PCT     (180U)

static void irr_enter(irr_ctx_t *ctx, irr_state_t next, uint32_t now_ms)
{
    ctx->state = next;
    ctx->t_state_ms = now_ms;
}

static void irr_to_fault(irr_ctx_t *ctx, irr_fault_t why, uint32_t now_ms)
{
    ctx->fault = why;
    irr_enter(ctx, IRR_ST_FAULT, now_ms);
}

static uint32_t irr_budget_remaining(const irr_ctx_t *ctx)
{
    uint32_t remaining = 0U;
    if (ctx->pumped_today_ms < ctx->cfg->daily_budget_ms) {
        remaining = ctx->cfg->daily_budget_ms - ctx->pumped_today_ms;
    }
    return remaining;
}

uint32_t irr_available_pulse_ms(const irr_ctx_t *ctx)
{
    uint32_t available = 0U;
    if ((ctx != NULL) && (ctx->cfg != NULL)) {
        const uint32_t remaining = irr_budget_remaining(ctx);
        available = (remaining < ctx->cfg->pulse_ms) ? remaining : ctx->cfg->pulse_ms;
    }
    return available;
}

static bool irr_can_start(const irr_ctx_t *ctx, const irr_in_t *in)
{
    return !in->level_low && !in->start_inhibited && (irr_available_pulse_ms(ctx) > 0U);
}

static irr_fault_t irr_check_current(const irr_ctx_t *ctx, const irr_in_t *in, uint32_t dt)
{
    irr_fault_t f = IRR_FAULT_NONE;

    if ((dt > IRR_SETTLE_MS) && in->pump_ma_valid) {
        const uint32_t lo = ((uint32_t)ctx->cfg->i_nom_ma * IRR_DRY_RUN_PCT) / 100U;
        const uint32_t hi = ((uint32_t)ctx->cfg->i_nom_ma * IRR_STALL_PCT) / 100U;

        if ((uint32_t)in->pump_ma < lo) {
            f = IRR_FAULT_DRY_RUN;
        } else if ((uint32_t)in->pump_ma > hi) {
            f = IRR_FAULT_STALL;
        } else {
            /* dong trong dai cho phep */
        }
    }
    return f;
}

static void irr_run(irr_ctx_t *ctx, const irr_in_t *in)
{
    const uint32_t dt = in->now_ms - ctx->t_state_ms;

    switch (ctx->state) {
    case IRR_ST_IDLE:
        if (!in->soil_ok) {
            irr_to_fault(ctx, IRR_FAULT_SOIL_SENSOR, in->now_ms);
        } else if (irr_can_start(ctx, in) &&
                   ((in->soil_x10 < ctx->cfg->low_x10) || in->manual_req)) {
            ctx->manual = in->manual_req;
            ctx->pulses = 1U;
            irr_enter(ctx, IRR_ST_PULSE, in->now_ms);
        } else {
            /* khong co viec can lam */
        }
        break;

    case IRR_ST_PULSE: {
        const irr_fault_t cf = in->pulse_stopped ? IRR_FAULT_NONE :
                               irr_check_current(ctx, in, dt);
        const uint32_t elapsed = in->pulse_stopped ? in->pulse_elapsed_ms : dt;
        const uint32_t limit = irr_available_pulse_ms(ctx);

        if (!in->soil_ok) {
            irr_to_fault(ctx, IRR_FAULT_SOIL_SENSOR, in->now_ms);
        } else if (cf != IRR_FAULT_NONE) {
            irr_to_fault(ctx, cf, in->now_ms);
        } else if (in->level_low || in->start_inhibited ||
                   (in->pulse_stopped && (elapsed < limit)) ||
                   (elapsed >= irr_budget_remaining(ctx))) {
            irr_enter(ctx, IRR_ST_COOLDOWN, in->now_ms);
        } else if (in->pulse_stopped || (elapsed >= limit)) {
            irr_enter(ctx, IRR_ST_SOAK, in->now_ms);
        } else {
            /* dang bom */
        }
        break;
    }

    case IRR_ST_SOAK:
        if (!in->soil_ok) {
            irr_to_fault(ctx, IRR_FAULT_SOIL_SENSOR, in->now_ms);
        } else if (dt >= ctx->cfg->soak_ms) {
            uint8_t limit = ctx->cfg->max_pulses;
            if (ctx->manual) {
                limit = 1U;
            }
            if ((in->soil_x10 >= ctx->cfg->high_x10) ||
                (ctx->pulses >= limit) || (!irr_can_start(ctx, in))) {
                irr_enter(ctx, IRR_ST_COOLDOWN, in->now_ms);
            } else {
                ctx->pulses = (uint8_t)(ctx->pulses + 1U);
                irr_enter(ctx, IRR_ST_PULSE, in->now_ms);
            }
        } else {
            /* dang cho nuoc ngam */
        }
        break;

    case IRR_ST_COOLDOWN:
        if (dt >= ctx->cfg->cooldown_ms) {
            irr_enter(ctx, IRR_ST_IDLE, in->now_ms);
        }
        break;

    case IRR_ST_FAULT:
        if ((ctx->fault == IRR_FAULT_SOIL_SENSOR) && in->soil_ok) {
            ctx->fault = IRR_FAULT_NONE;
            irr_enter(ctx, IRR_ST_COOLDOWN, in->now_ms);
        }
        break;

    default:
        irr_to_fault(ctx, IRR_FAULT_INTERNAL, in->now_ms);
        break;
    }
}

bool irr_cfg_valid(const irr_cfg_t *cfg)
{
    bool ok = false;

    if (cfg != NULL) {
        ok = (cfg->low_x10 < cfg->high_x10) &&
             (cfg->high_x10 <= IRR_PCT_MAX_X10) &&
             (cfg->pulse_ms > 0U) &&
             (cfg->max_pulses > 0U) &&
             (cfg->i_nom_ma > 0U);
    }
    return ok;
}

void irr_init(irr_ctx_t *ctx, const irr_cfg_t *cfg, uint32_t now_ms)
{
    if (ctx != NULL) {
        ctx->cfg = cfg;
        ctx->t_state_ms = now_ms;
        ctx->pumped_today_ms = 0U;
        ctx->pulses = 0U;
        ctx->manual = false;
        if (irr_cfg_valid(cfg)) {
            ctx->state = IRR_ST_IDLE;
            ctx->fault = IRR_FAULT_NONE;
        } else {
            ctx->state = IRR_ST_FAULT;
            ctx->fault = IRR_FAULT_CONFIG;
        }
    }
}

void irr_step(irr_ctx_t *ctx, const irr_in_t *in, irr_out_t *out)
{
    if ((ctx != NULL) && (in != NULL) && (out != NULL)) {
        const bool was_pumping = ctx->state == IRR_ST_PULSE;
        const uint32_t elapsed = in->pulse_stopped ? in->pulse_elapsed_ms :
                                 (in->now_ms - ctx->t_state_ms);
        irr_run(ctx, in);
        if (was_pumping && (ctx->state != IRR_ST_PULSE)) {
            const uint32_t room = UINT32_MAX - ctx->pumped_today_ms;
            ctx->pumped_today_ms += (elapsed < room) ? elapsed : room;
        }
        out->state   = ctx->state;
        out->fault   = ctx->fault;
        out->pump_on = (ctx->state == IRR_ST_PULSE);
    }
}

void irr_new_day(irr_ctx_t *ctx)
{
    if (ctx != NULL) {
        ctx->pumped_today_ms = 0U;
    }
}

void irr_clear_fault(irr_ctx_t *ctx, uint32_t now_ms)
{
    if ((ctx != NULL) && (ctx->state == IRR_ST_FAULT) &&
        (ctx->fault != IRR_FAULT_CONFIG)) {
        ctx->fault = IRR_FAULT_NONE;
        irr_enter(ctx, IRR_ST_COOLDOWN, now_ms);
    }
}
