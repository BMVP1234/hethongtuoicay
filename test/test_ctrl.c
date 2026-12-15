/* Kiem thu loi dieu khien tren may tinh (ngoai pham vi MISRA). */
#include <assert.h>
#include <stdio.h>
#include "irr_ctrl.h"

static const irr_cfg_t CFG = {
    350U, 600U, 3000U, 90000U, 600000U, 240000U, 300U, 4U
};

static irr_out_t run(irr_ctx_t *c, uint32_t t, uint16_t soil, bool ok, uint16_t ma)
{
    irr_in_t  in = {0};
    irr_out_t out = {IRR_ST_IDLE, IRR_FAULT_NONE, false};
    in.now_ms = t; in.soil_x10 = soil; in.soil_ok = ok;
    in.pump_ma = ma; in.pump_ma_valid = (ma != 0U);
    irr_step(c, &in, &out);
    return out;
}

int main(void)
{
    irr_ctx_t c; irr_out_t o;
    uint32_t t; uint8_t maxp = 0U; bool reached = false;

    /* 1. dat kho -> bat dau xung, het xung -> ngam */
    irr_init(&c, &CFG, 0U);
    o = run(&c, 1000U, 300U, true, 0U);
    assert(o.state == IRR_ST_PULSE && o.pump_on);
    o = run(&c, 4000U, 300U, true, 300U);
    assert(o.state == IRR_ST_SOAK && !o.pump_on);

    /* 2. dat uot -> khong tuoi */
    irr_init(&c, &CFG, 0U);
    o = run(&c, 1000U, 500U, true, 0U);
    assert(o.state == IRR_ST_IDLE && !o.pump_on);

    /* 3. chay kho (dong thap) -> FAULT, bom tat, chi thoat khi xoa loi */
    irr_init(&c, &CFG, 0U);
    (void)run(&c, 1000U, 300U, true, 0U);
    o = run(&c, 2500U, 300U, true, 50U);
    assert(o.state == IRR_ST_FAULT && o.fault == IRR_FAULT_DRY_RUN && !o.pump_on);
    o = run(&c, 3000U, 300U, true, 300U);
    assert(o.state == IRR_ST_FAULT);
    irr_clear_fault(&c, 3500U);
    o = run(&c, 3600U, 300U, true, 0U);
    assert(o.state == IRR_ST_COOLDOWN);

    /* 4. ket bom (dong cao) -> FAULT STALL */
    irr_init(&c, &CFG, 0U);
    (void)run(&c, 1000U, 300U, true, 0U);
    o = run(&c, 2500U, 300U, true, 800U);
    assert(o.state == IRR_ST_FAULT && o.fault == IRR_FAULT_STALL && !o.pump_on);

    /* 5. cam bien hong -> FAULT, hoi phuc tu dong khi cam bien tot */
    irr_init(&c, &CFG, 0U);
    o = run(&c, 1000U, 300U, false, 0U);
    assert(o.state == IRR_ST_FAULT && o.fault == IRR_FAULT_SOIL_SENSOR);
    o = run(&c, 2000U, 300U, true, 0U);
    assert(o.state == IRR_ST_COOLDOWN);

    /* 6. het ngan sach nuoc trong ngay -> khong bat dau; sang ngay moi thi tuoi lai */
    irr_init(&c, &CFG, 0U);
    c.pumped_today_ms = 240000U;
    o = run(&c, 1000U, 300U, true, 0U);
    assert(o.state == IRR_ST_IDLE && !o.pump_on);
    irr_new_day(&c);
    o = run(&c, 2000U, 300U, true, 0U);
    assert(o.state == IRR_ST_PULSE);

    /* 7. cau hinh sai -> FAULT ngay tu dau, khong the xoa */
    {
        const irr_cfg_t bad = {600U, 350U, 3000U, 1U, 1U, 1U, 300U, 4U};
        irr_init(&c, &bad, 0U);
        o = run(&c, 1000U, 300U, true, 0U);
        assert(o.state == IRR_ST_FAULT && o.fault == IRR_FAULT_CONFIG);
        irr_clear_fault(&c, 2000U);
        o = run(&c, 2100U, 300U, true, 0U);
        assert(o.state == IRR_ST_FAULT);
    }

    /* 8. het nuoc -> khong bat dau; het nuoc giua xung -> dung bom */
    irr_init(&c, &CFG, 0U);
    {
        irr_in_t in = {0}; irr_out_t out = {IRR_ST_IDLE, IRR_FAULT_NONE, false};
        in.now_ms = 1000U; in.soil_x10 = 300U; in.soil_ok = true; in.level_low = true;
        irr_step(&c, &in, &out);
        assert(out.state == IRR_ST_IDLE && !out.pump_on);
        in.level_low = false; in.now_ms = 2000U;
        irr_step(&c, &in, &out);
        assert(out.state == IRR_ST_PULSE);
        in.level_low = true; in.now_ms = 3000U;
        irr_step(&c, &in, &out);
        assert(out.state == IRR_ST_COOLDOWN && !out.pump_on);
    }

    /* 9. tuoi thu cong: dung 1 xung roi nghi, ke ca khi dat da du am */
    irr_init(&c, &CFG, 0U);
    {
        irr_in_t in = {0}; irr_out_t out = {IRR_ST_IDLE, IRR_FAULT_NONE, false};
        in.now_ms = 1000U; in.soil_x10 = 500U; in.soil_ok = true; in.manual_req = true;
        irr_step(&c, &in, &out);
        assert(out.state == IRR_ST_PULSE);
        in.manual_req = false; in.now_ms = 4000U;
        irr_step(&c, &in, &out);
        assert(out.state == IRR_ST_SOAK);
        in.now_ms = 94000U;
        irr_step(&c, &in, &out);
        assert(out.state == IRR_ST_COOLDOWN);
    }

    /* 10. dat luon kho: khong vuot so xung toi da, khong vuot ngan sach */
    irr_init(&c, &CFG, 0U);
    for (t = 1000U; t < 1000U + (93000U * 6U); t += 1000U) {
        o = run(&c, t, 300U, true, (o.pump_on) ? 300U : 0U);
        if (c.pulses > maxp) { maxp = c.pulses; }
        if (o.state == IRR_ST_COOLDOWN) { reached = true; break; }
    }
    assert(reached);
    assert(maxp == 4U);
    assert(c.pumped_today_ms <= CFG.daily_budget_ms);

    /* Phao can trong luc ngam: khong bat xung thu hai. */
    irr_init(&c, &CFG, 0U);
    (void)run(&c, 1000U, 300U, true, 0U);
    (void)run(&c, 4000U, 300U, true, 300U);
    {
        irr_in_t in = {0};
        in.now_ms = 94000U; in.soil_x10 = 300U; in.soil_ok = true; in.level_low = true;
        irr_step(&c, &in, &o);
        assert(o.state == IRR_ST_COOLDOWN && !o.pump_on && c.pulses == 1U);
    }

    /* Gioi han that cua xung la phan ngan sach con lai. */
    irr_init(&c, &CFG, 0U);
    c.pumped_today_ms = CFG.daily_budget_ms - 1500U;
    o = run(&c, 1000U, 300U, true, 0U);
    assert(o.pump_on && irr_available_pulse_ms(&c) == 1500U);
    {
        irr_in_t in = {0};
        in.now_ms = 7000U; in.soil_x10 = 300U; in.soil_ok = true;
        in.pulse_stopped = true; in.pulse_elapsed_ms = 1500U;
        irr_step(&c, &in, &o);
        assert(o.state == IRR_ST_COOLDOWN && !o.pump_on);
        assert(c.pumped_today_ms == CFG.daily_budget_ms);
    }

    /* Doc dong sau khi timer tat PWM khong duoc tao loi chay kho. */
    irr_init(&c, &CFG, 0U);
    (void)run(&c, 1000U, 300U, true, 0U);
    {
        irr_in_t in = {0};
        in.now_ms = 15000U; in.soil_x10 = 300U; in.soil_ok = true;
        in.pulse_stopped = true; in.pulse_elapsed_ms = 3000U;
        in.pump_ma_valid = true;
        irr_step(&c, &in, &o);
        assert(o.state == IRR_ST_SOAK && o.fault == IRR_FAULT_NONE && !o.pump_on);
        assert(c.pumped_today_ms == 3000U);
        in.now_ms += CFG.soak_ms;
        in.pulse_stopped = false;
        in.start_inhibited = true;
        irr_step(&c, &in, &o);
        assert(o.state == IRR_ST_COOLDOWN && !o.pump_on);
    }

    /* Dau ra bi cat som: ket thuc dot tuoi du phao da tro lai binh thuong. */
    irr_init(&c, &CFG, 0U);
    (void)run(&c, 1000U, 300U, true, 0U);
    {
        irr_in_t in = {0};
        in.now_ms = 2500U; in.soil_x10 = 300U; in.soil_ok = true;
        in.pulse_stopped = true; in.pulse_elapsed_ms = 1000U;
        irr_step(&c, &in, &o);
        assert(o.state == IRR_ST_COOLDOWN && !o.pump_on);
        assert(c.pumped_today_ms == 1000U);
    }

    printf("OK: tat ca kiem thu dat\n");
    return 0;
}
