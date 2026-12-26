/*
 * USB 3.0 PHY driver for Tegra X1
 *
 * Based on the PLLE and XUSB pad control drivers of the Linux kernel:
 * Copyright (c) 2012-2020, NVIDIA CORPORATION. All rights reserved.
 * Copyright (c) 2015 Google, Inc.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <usb/usb_t210.h>
#include <usb/xusb_phy.h>

#include <power/max77620.h>
#include <power/max7762x.h>
#include <soc/clock.h>
#include <soc/hw_init.h>
#include <soc/i2c.h>
#include <soc/t210.h>
#include <soc/timer.h>

#define XUSB_PHY_TIMEOUT 100000 // 100ms.

typedef struct _xusb_phy_ctxt_t
{
	bool enabled;
	bool tegra_t210;

	// State to restore.
	u32 plle_base;
	u32 plle_misc;
	u32 plle_aux;
	u32 plle_ss;
	u32 pllp_misc1;
	u32 uphy_mgmt;
	u32 uphy_reset;
	u8  ldo1;
	u8  ldo7;
} xusb_phy_ctxt_t;

static xusb_phy_ctxt_t phy;

static int _xusb_phy_wait(vu32 *reg, u32 mask, u32 val)
{
	u32 timeout = get_tmr_us() + XUSB_PHY_TIMEOUT;
	while ((*reg & mask) != val)
	{
		if ((s32)(get_tmr_us() - timeout) > 0)
			return 1;

		usleep(10);
	}

	return 0;
}

static int _xusb_phy_enable_plle()
{
	// Use oscillator as parent and control it by software.
	CLOCK(CLK_RST_CONTROLLER_PLLE_AUX) = (CLOCK(CLK_RST_CONTROLLER_PLLE_AUX) & ~(PLLE_AUX_PLLRE_SEL | PLLE_AUX_PLLP_SEL)) |
										 PLLE_AUX_SS_SWCTL | PLLE_AUX_ENABLE_SWCTL;

	// Disable lock override.
	CLOCK(CLK_RST_CONTROLLER_PLLE_BASE) &= ~BIT(30);

	// Disable IDDQ and enable lock.
	CLOCK(CLK_RST_CONTROLLER_PLLE_MISC) = (CLOCK(CLK_RST_CONTROLLER_PLLE_MISC) & ~(PLLE_MISC_IDDQ_SWVALUE | PLLE_MISC_VREG_BG_CTRL_MASK | PLLE_MISC_VREG_CTRL_MASK)) |
										  PLLE_MISC_IDDQ_SWCTL | PLLE_MISC_LOCK_ENABLE | PLLE_MISC_PTS;
	usleep(5);

	// Disable spread spectrum.
	CLOCK(CLK_RST_CONTROLLER_PLLE_SS_CNTL) |= PLLE_SS_CNTL_SSC_BYP | PLLE_SS_CNTL_INTERP_RESET | PLLE_SS_CNTL_BYPASS_SS;

	// Set 100 MHz. DIVM: 2, DIVN: 125, DIVCML: 14.
	CLOCK(CLK_RST_CONTROLLER_PLLE_BASE) = (CLOCK(CLK_RST_CONTROLLER_PLLE_BASE) & ~PLLE_BASE_DIV_MASK) | (14 << 24) | (125 << 8) | 2;
	usleep(1);

	CLOCK(CLK_RST_CONTROLLER_PLLE_BASE) |= PLLE_BASE_ENABLE;
	if (_xusb_phy_wait(&CLOCK(CLK_RST_CONTROLLER_PLLE_MISC), PLLE_MISC_LOCK, PLLE_MISC_LOCK))
		return 1;
	usleep(50);

	// Set spread spectrum coefficients and enable it.
	CLOCK(CLK_RST_CONTROLLER_PLLE_SS_CNTL) = (CLOCK(CLK_RST_CONTROLLER_PLLE_SS_CNTL) & ~(PLLE_SS_CNTL_CENTER | PLLE_SS_CNTL_INVERT | PLLE_SS_CNTL_COEFF_MASK)) |
											 (phy.tegra_t210 ? ((0x23 << 24) | (1 << 16) | 0x21) : ((0x20 << 24) | (1 << 16) | 0x25));
	CLOCK(CLK_RST_CONTROLLER_PLLE_SS_CNTL) &= ~(PLLE_SS_CNTL_SSC_BYP | PLLE_SS_CNTL_BYPASS_SS);
	usleep(1);
	CLOCK(CLK_RST_CONTROLLER_PLLE_SS_CNTL) &= ~PLLE_SS_CNTL_INTERP_RESET;
	usleep(1);

	return 0;
}

static void _xusb_phy_config_t210b01(u32 lane)
{
	static const u32 lane_cfg[] = {
		0x010002, 0x040032, 0x070022, 0x352587, 0x490FC7, 0x520001,
		0x533C0F, 0x56C00F, 0x5DFF07, 0x5E141A, 0x970080
	};
	static const u32 pll_cfg[] = { 0x020000, 0x037051, 0x250130, 0x1E0017 };

	for (u32 i = 0; i < ARRAY_SIZE(lane_cfg); i++)
		XUSB_PADCTL(XUSB_PADCTL_UPHY_MISC_PAD_P0_CTL8 + lane * 0x40) = PADCTL_UPHY_CFG_RESET | PADCTL_UPHY_CFG_WS | lane_cfg[i];

	for (u32 i = 0; i < ARRAY_SIZE(pll_cfg); i++)
		XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL10) = PADCTL_UPHY_CFG_RESET | PADCTL_UPHY_CFG_WS | pll_cfg[i];
}

static int _xusb_phy_enable_uphy_pll()
{
	vu32 *ctl1 = &XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL1);
	vu32 *ctl2 = &XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL2);
	vu32 *ctl4 = &XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL4);
	vu32 *ctl8 = &XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL8);

	// Control it by software.
	*ctl1 |= UPHY_PLL_CTL1_PWR_OVRD;
	*ctl2 |= UPHY_PLL_CTL2_CAL_OVRD;
	*ctl8 |= UPHY_PLL_CTL8_RCAL_OVRD;

	// Set clocks and dividers for USB 3.0 and power it up.
	*ctl4 = (*ctl4 & ~(UPHY_PLL_CTL4_TXCLKREF_SEL_MASK | UPHY_PLL_CTL4_REFCLK_SEL_MASK)) | UPHY_PLL_CTL4_TXCLKREF_SEL(2) | UPHY_PLL_CTL4_TXCLKREF_EN;
	*ctl1 = (*ctl1 & ~(UPHY_PLL_CTL1_FREQ_MDIV_MASK | UPHY_PLL_CTL1_FREQ_NDIV_MASK)) | UPHY_PLL_CTL1_FREQ_NDIV(25);
	*ctl1 &= ~UPHY_PLL_CTL1_IDDQ;
	*ctl1 &= ~UPHY_PLL_CTL1_SLEEP_MASK;
	usleep(10);
	*ctl4 |= UPHY_PLL_CTL4_REFCLKBUF_EN;

	// Calibrate PLL.
	*ctl2 |= UPHY_PLL_CTL2_CAL_EN;
	if (_xusb_phy_wait(ctl2, UPHY_PLL_CTL2_CAL_DONE, UPHY_PLL_CTL2_CAL_DONE))
		return 1;
	*ctl2 &= ~UPHY_PLL_CTL2_CAL_EN;
	if (_xusb_phy_wait(ctl2, UPHY_PLL_CTL2_CAL_DONE, 0))
		return 1;

	// Enable PLL.
	*ctl1 |= UPHY_PLL_CTL1_ENABLE;
	if (_xusb_phy_wait(ctl1, UPHY_PLL_CTL1_LOCKDET, UPHY_PLL_CTL1_LOCKDET))
		return 1;

	// Calibrate resistors.
	*ctl8 |= UPHY_PLL_CTL8_RCAL_EN | UPHY_PLL_CTL8_RCAL_CLK_EN;
	if (_xusb_phy_wait(ctl8, UPHY_PLL_CTL8_RCAL_DONE, UPHY_PLL_CTL8_RCAL_DONE))
		return 1;
	*ctl8 &= ~UPHY_PLL_CTL8_RCAL_EN;
	if (_xusb_phy_wait(ctl8, UPHY_PLL_CTL8_RCAL_DONE, 0))
		return 1;
	*ctl8 &= ~UPHY_PLL_CTL8_RCAL_CLK_EN;

	return 0;
}

xusb_phy_res_t xusb_phy_enable()
{
	// Do not touch clocks that are already in use.
	if ((CLOCK(CLK_RST_CONTROLLER_PLLE_BASE)       & PLLE_BASE_ENABLE)    ||
		(CLOCK(CLK_RST_CONTROLLER_PLLE_AUX)        & PLLE_AUX_SEQ_ENABLE) ||
		(CLOCK(CLK_RST_CONTROLLER_XUSBIO_PLL_CFG0) & XUSBIO_PLL_CFG0_SEQ_ENABLE))
		return XUSB_PHY_ERR_IN_USE;

	phy.tegra_t210 = hw_get_chip_id() == GP_HIDREV_MAJOR_T210;
	phy.plle_base  = CLOCK(CLK_RST_CONTROLLER_PLLE_BASE);
	phy.plle_misc  = CLOCK(CLK_RST_CONTROLLER_PLLE_MISC);
	phy.plle_aux   = CLOCK(CLK_RST_CONTROLLER_PLLE_AUX);
	phy.plle_ss    = CLOCK(CLK_RST_CONTROLLER_PLLE_SS_CNTL);
	phy.pllp_misc1 = CLOCK(CLK_RST_CONTROLLER_PLLP_MISC1);
	phy.uphy_mgmt  = CLOCK(CLK_RST_CONTROLLER_PEX_SATA_USB_RX_BYP);
	phy.uphy_reset = CLOCK(CLK_RST_CONTROLLER_RST_DEVICES_Y) & BIT(CLK_Y_PEX_USB_UPHY);
	phy.ldo1       = i2c_recv_byte(I2C_5, MAX77620_I2C_ADDR, MAX77620_REG_LDO1_CFG);
	phy.ldo7       = i2c_recv_byte(I2C_5, MAX77620_I2C_ADDR, MAX77620_REG_LDO7_CFG);
	phy.enabled    = true;

	// Port 0 uses a different lane on each SoC.
	const u32 lane = phy.tegra_t210 ? 6 : 5;

	xusb_phy_res_t res = XUSB_PHY_ERR_POWER;

	// Power up the PHY and, on T210, its PLL.
	if (max7762x_regulator_set_voltage(REGULATOR_LDO1, 1050000) || max7762x_regulator_enable(REGULATOR_LDO1, true))
		goto error;
	if (phy.tegra_t210 && (max7762x_regulator_set_voltage(REGULATOR_LDO7, 1050000) || max7762x_regulator_enable(REGULATOR_LDO7, true)))
		goto error;

	res = XUSB_PHY_ERR_PLLE;
	if (_xusb_phy_enable_plle())
		goto error;

	// Enable the PHY management clock. PLLP / 4: 102 MHz.
	if (!phy.tegra_t210)
	{
		CLOCK(CLK_RST_CONTROLLER_PLLP_MISC1) |= PLLP_MISC1_HSIO_EN | PLLP_MISC1_XUSB_EN;
		CLOCK(CLK_RST_CONTROLLER_PEX_SATA_USB_RX_BYP) = (phy.uphy_mgmt & ~(UPHY_MGMT_CLK_EN | UPHY_MGMT_CLK_DIV_MASK)) | 6;
		usleep(1);
		CLOCK(CLK_RST_CONTROLLER_PEX_SATA_USB_RX_BYP) |= UPHY_MGMT_CLK_EN;
		usleep(2);
	}

	// Clear PHY reset.
	CLOCK(CLK_RST_CONTROLLER_RST_DEV_Y_CLR) = BIT(CLK_Y_PEX_USB_UPHY);
	usleep(2);

	if (phy.tegra_t210)
	{
		XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL2) = (XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL2) & ~UPHY_PLL_CTL2_CAL_CTRL_MASK) | UPHY_PLL_CTL2_CAL_CTRL(0x136);
		XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL5) = (XUSB_PADCTL(XUSB_PADCTL_UPHY_PLL_P0_CTL5) & ~UPHY_PLL_CTL5_DCO_CTRL_MASK) | UPHY_PLL_CTL5_DCO_CTRL(0x2A);
	}
	else
		_xusb_phy_config_t210b01(lane);

	res = XUSB_PHY_ERR_PLL;
	if (_xusb_phy_enable_uphy_pll())
		goto error;

	// Disable the protection of the USB2 pads.
	if (!phy.tegra_t210)
		for (u32 i = 0; i < 4; i++)
			XUSB_PADCTL(XUSB_PADCTL_USB2_BATTERY_CHRG_OTGPAD0_CTL1 + i * 0x40) |= PADCTL_USB2_BATTERY_CHRG_VREG_FIX18;

	// Assign lane to XUSB and take it out of IDDQ.
	XUSB_PADCTL(XUSB_PADCTL_USB3_PAD_MUX) = (XUSB_PADCTL(XUSB_PADCTL_USB3_PAD_MUX) & ~PADCTL_USB3_PAD_MUX_PCIE_LANE_MASK(lane)) |
											PADCTL_USB3_PAD_MUX_PCIE_LANE_XUSB(lane) | PADCTL_USB3_PAD_MUX_PCIE_IDDQ_DISABLE(lane);

	// Release the clamps of the pad muxes.
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) &= ~PADCTL_ELPG_PROGRAM_1_AUX_MUX_LP0_CLAMP_EN;
	usleep(100);
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) &= ~PADCTL_ELPG_PROGRAM_1_AUX_MUX_LP0_CLAMP_EN_EARLY;
	usleep(100);
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) &= ~PADCTL_ELPG_PROGRAM_1_AUX_MUX_LP0_VCORE_DOWN;

	// Set termination and equalizer.
	XUSB_PADCTL(XUSB_PADCTL_UPHY_USB3_PAD0_ECTL1) = (XUSB_PADCTL(XUSB_PADCTL_UPHY_USB3_PAD0_ECTL1) & ~(3 << 16)) | (2 << 16);
	XUSB_PADCTL(XUSB_PADCTL_UPHY_USB3_PAD0_ECTL2) = (XUSB_PADCTL(XUSB_PADCTL_UPHY_USB3_PAD0_ECTL2) & 0xFFFF0000) | 0xFC;
	XUSB_PADCTL(XUSB_PADCTL_UPHY_USB3_PAD0_ECTL3) = 0xC0077F1F;
	XUSB_PADCTL(XUSB_PADCTL_UPHY_USB3_PAD0_ECTL4) = (XUSB_PADCTL(XUSB_PADCTL_UPHY_USB3_PAD0_ECTL4) & 0xFFFF) | (0x1C7 << 16);
	XUSB_PADCTL(XUSB_PADCTL_UPHY_USB3_PAD0_ECTL6) = 0xFCF01368;

	// Power up port 0 and release its clamps.
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) &= ~PADCTL_ELPG_PROGRAM_1_SSP0_VCORE_DOWN;
	usleep(100);
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) &= ~PADCTL_ELPG_PROGRAM_1_SSP0_CLAMP_EN_EARLY;
	usleep(100);
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) &= ~PADCTL_ELPG_PROGRAM_1_SSP0_CLAMP_EN;

	return XUSB_PHY_OK;

error:
	xusb_phy_disable();

	return res;
}

void xusb_phy_disable()
{
	if (!phy.enabled)
		return;

	// Clamp port 0 and power it down. The rest of the pad control registers get reset with XUSB.
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) |= PADCTL_ELPG_PROGRAM_1_SSP0_CLAMP_EN_EARLY;
	usleep(100);
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) |= PADCTL_ELPG_PROGRAM_1_SSP0_CLAMP_EN;
	usleep(250);
	XUSB_PADCTL(XUSB_PADCTL_ELPG_PROGRAM_1) |= PADCTL_ELPG_PROGRAM_1_SSP0_VCORE_DOWN;

	// Set PHY reset.
	CLOCK(CLK_RST_CONTROLLER_RST_DEV_Y_SET) = BIT(CLK_Y_PEX_USB_UPHY);
	usleep(2);

	// Disable PLLE.
	CLOCK(CLK_RST_CONTROLLER_PLLE_BASE) &= ~PLLE_BASE_ENABLE;
	CLOCK(CLK_RST_CONTROLLER_PLLE_MISC) |= PLLE_MISC_IDDQ_SWCTL | PLLE_MISC_IDDQ_SWVALUE;
	usleep(1);

	// Restore everything else.
	CLOCK(CLK_RST_CONTROLLER_PLLE_BASE)    = phy.plle_base;
	CLOCK(CLK_RST_CONTROLLER_PLLE_MISC)    = phy.plle_misc;
	CLOCK(CLK_RST_CONTROLLER_PLLE_AUX)     = phy.plle_aux;
	CLOCK(CLK_RST_CONTROLLER_PLLE_SS_CNTL) = phy.plle_ss;
	if (!phy.tegra_t210)
	{
		CLOCK(CLK_RST_CONTROLLER_PEX_SATA_USB_RX_BYP) = phy.uphy_mgmt;
		CLOCK(CLK_RST_CONTROLLER_PLLP_MISC1)          = phy.pllp_misc1;
	}
	if (!phy.uphy_reset)
		CLOCK(CLK_RST_CONTROLLER_RST_DEV_Y_CLR) = BIT(CLK_Y_PEX_USB_UPHY);

	i2c_send_byte(I2C_5, MAX77620_I2C_ADDR, MAX77620_REG_LDO1_CFG, phy.ldo1);
	if (phy.tegra_t210)
		i2c_send_byte(I2C_5, MAX77620_I2C_ADDR, MAX77620_REG_LDO7_CFG, phy.ldo7);

	phy.enabled = false;
}
