#ifndef IRR_CTRL_H
#define IRR_CTRL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IRR_PCT_MAX_X10 (1000U)   /* 100.0 % */

typedef enum {
    IRR_ST_IDLE = 0,
    IRR_ST_PULSE,
    IRR_ST_SOAK,
    IRR_ST_COOLDOWN,
    IRR_ST_FAULT
} irr_state_t;

typedef enum {
    IRR_FAULT_NONE = 0,
    IRR_FAULT_SOIL_SENSOR,
    IRR_FAULT_DRY_RUN,
    IRR_FAULT_STALL,
    IRR_FAULT_CONFIG,
    IRR_FAULT_INTERNAL
} irr_fault_t;

typedef struct {
    uint16_t low_x10;           /* nguong duoi, don vi 0.1 %          */
    uint16_t high_x10;          /* nguong tren, don vi 0.1 %          */
    uint32_t pulse_ms;          /* do dai moi xung bom                */
    uint32_t soak_ms;           /* thoi gian cho nuoc ngam            */
    uint32_t cooldown_ms;       /* nghi giua hai dot tuoi             */
    uint32_t daily_budget_ms;   /* tong thoi gian bom toi da moi ngay */
    uint16_t i_nom_ma;          /* dong bom dinh muc (mA)             */
    uint8_t  max_pulses;        /* so xung toi da moi dot tuoi        */
} irr_cfg_t;

typedef struct {
    uint32_t now_ms;
    uint16_t soil_x10;
    uint16_t pump_ma;
    bool     soil_ok;
    bool     level_low;
    bool     pump_ma_valid;
    bool     manual_req;
    bool     start_inhibited;   /* platform interlock; applies to every start */
    bool     pulse_stopped;     /* platform already switched the output off */
    uint32_t pulse_elapsed_ms;  /* measured duration when pulse_stopped */
} irr_in_t;

typedef struct {
    irr_state_t state;
    irr_fault_t fault;
    bool        pump_on;
} irr_out_t;

typedef struct {
    const irr_cfg_t *cfg;
    uint32_t         t_state_ms;
    uint32_t         pumped_today_ms;
    irr_state_t      state;
    irr_fault_t      fault;
    uint8_t          pulses;
    bool             manual;
} irr_ctx_t;

bool irr_cfg_valid(const irr_cfg_t *cfg);
void irr_init(irr_ctx_t *ctx, const irr_cfg_t *cfg, uint32_t now_ms);
void irr_step(irr_ctx_t *ctx, const irr_in_t *in, irr_out_t *out);
uint32_t irr_available_pulse_ms(const irr_ctx_t *ctx);
void irr_new_day(irr_ctx_t *ctx);
void irr_clear_fault(irr_ctx_t *ctx, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* IRR_CTRL_H */
