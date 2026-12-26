/*
 * USB 3.0 PHY driver for Tegra X1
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

#ifndef _XUSB_PHY_H_
#define _XUSB_PHY_H_

typedef enum _xusb_phy_res_t
{
	XUSB_PHY_OK         = 0,
	XUSB_PHY_ERR_IN_USE = 1, // Clocks are already in use.
	XUSB_PHY_ERR_POWER  = 2, // Regulators failed.
	XUSB_PHY_ERR_PLLE   = 3, // Reference clock didn't lock.
	XUSB_PHY_ERR_PLL    = 4  // PHY PLL didn't calibrate or lock.
} xusb_phy_res_t;

xusb_phy_res_t xusb_phy_enable();
void xusb_phy_disable();

#endif
