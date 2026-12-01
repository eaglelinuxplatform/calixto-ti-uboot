// SPDX-License-Identifier: GPL-2.0+
/*
 * Board specific initialization for Calixto AM64x Optima
 *
 * Copyright (C) 2026 Calixto Systems Pvt Ltd.
 * Based on board/ti/am64x/evm.c:
 * Copyright (C) 2020-2022 Texas Instruments Incorporated - https://www.ti.com/
 */

#include <dm.h>
#include <efi_loader.h>
#include <env.h>
#include <memalign.h>
#include <mmc.h>
#include <asm/io.h>
#include <k3-ddrss.h>
#include <linux/delay.h>
#include <spl.h>
#include <sysreset.h>
#include <fdt_support.h>
#include <asm/arch/hardware.h>
#include <asm/arch/k3-ddr.h>

DECLARE_GLOBAL_DATA_PTR;

/* TODO: replace TI SK GUIDs with Calixto-owned GUIDs */
struct efi_fw_image fw_images[] = {
        {
                .image_type_id = AM64X_SK_TIBOOT3_IMAGE_GUID,
                .fw_name = u"AM64X_SK_TIBOOT3",
                .image_index = 1,
        },
        {
                .image_type_id = AM64X_SK_SPL_IMAGE_GUID,
                .fw_name = u"AM64X_SK_SPL",
                .image_index = 2,
        },
        {
                .image_type_id = AM64X_SK_UBOOT_IMAGE_GUID,
                .fw_name = u"AM64X_SK_UBOOT",
                .image_index = 3,
        }
};

struct efi_capsule_update_info update_info = {
        .dfu_string = NULL,     /* no OSPI on optima; set eMMC layout later */
        .num_images = ARRAY_SIZE(fw_images),
        .images = fw_images,
};

#if defined(CONFIG_SPL_LOAD_FIT)
int board_fit_config_name_match(const char *name)
{
        if (!strcmp(name, "k3-am64x-r5-calixto-optima_1GB") ||
            !strcmp(name, "k3-am64x-calixto-optima_1GB"))
                return 0;

        return -1;
}
#endif

#if defined(CONFIG_XPL_BUILD)
#if CONFIG_IS_ENABLED(USB_STORAGE)
static int fixup_usb_boot(const void *fdt_blob)
{
        int ret = 0;

        switch (spl_boot_device()) {
        case BOOT_DEVICE_USB:
                ret = fdt_find_and_setprop((void *)fdt_blob,
                                           "/bus@f4000/cdns-usb@f900000/usb@f400000",
                                           "dr_mode", "host", 5, 0);
                if (ret)
                        printf("%s: fdt_find_and_setprop() failed:%d\n",
                               __func__, ret);
                fallthrough;
        default:
                break;
        }

        return ret;
}
#endif

void spl_perform_board_fixups(struct spl_image_info *spl_image)
{
        if (IS_ENABLED(CONFIG_K3_DDRSS)) {
                if (IS_ENABLED(CONFIG_K3_INLINE_ECC))
                        fixup_ddr_driver_for_ecc(spl_image);
        } else {
                fixup_memory_node(spl_image);
        }

#if CONFIG_IS_ENABLED(USB_STORAGE)
        fixup_usb_boot(spl_image->fdt_addr);
#endif
}
#endif

#if CONFIG_IS_ENABLED(ENV_IS_IN_FAT)
/*
 * Keep the saved environment (uboot.env on FAT partition 1) on the MMC
 * device U-Boot was booted from: SD card -> mmc 1, otherwise the eMMC
 * (mmc 0), which is always fitted on the SoM.
 */
int mmc_get_env_dev(void)
{
        if (get_boot_device() == BOOT_DEVICE_MMC2)
                return 1;

        return 0;
}
#endif

#if !defined(CONFIG_XPL_BUILD) && CONFIG_IS_ENABLED(SYSRESET)
/*
 * A warm reset does not reset the eMMC on this board, so the ROM cannot do
 * the eMMC boot operation unless the eMMC is in pre-boot state. Send
 * CMD0 GO_PRE_IDLE_STATE before every reset when booted from eMMC.
 * Returns -EPROTONOSUPPORT so the walk continues to sysreset-ti-sci,
 * which does the actual reset.
 */
#define MMC_GO_PRE_IDLE_ARG     0xF0F0F0F0

static int optima_emmc_preidle_request(struct udevice *dev,
                                       enum sysreset_t type)
{
        struct mmc_cmd cmd = {
                .cmdidx = MMC_CMD_GO_IDLE_STATE,
                .cmdarg = MMC_GO_PRE_IDLE_ARG,
                .resp_type = MMC_RSP_NONE,
        };
        struct mmc *mmc;
        int ret;

        if (type != SYSRESET_WARM && type != SYSRESET_COLD)
                return -EPROTONOSUPPORT;

        if (get_boot_device() != BOOT_DEVICE_MMC1)
                return -EPROTONOSUPPORT;

        mmc = find_mmc_device(0);
        if (mmc && !mmc_init(mmc)) {
                ret = mmc_send_cmd(mmc, &cmd, NULL);
                printf("eMMC: GO_PRE_IDLE before reset: %s\n",
                       ret ? "failed" : "OK");
                udelay(1000);
        }

        return -EPROTONOSUPPORT;
}

static struct sysreset_ops optima_emmc_preidle_ops = {
        .request = optima_emmc_preidle_request,
};

U_BOOT_DRIVER(optima_emmc_preidle) = {
        .name   = "optima_emmc_preidle",
        .id     = UCLASS_SYSRESET,
        .ops    = &optima_emmc_preidle_ops,
};

U_BOOT_DRVINFO(optima_emmc_preidle) = {
        .name   = "optima_emmc_preidle",
};
#endif

#ifdef CONFIG_BOARD_LATE_INIT
/*
 * Load the kernel and rootfs from the same MMC device U-Boot was booted
 * from, so one set of boot images works on both SD card and eMMC.
 * Other boot modes keep the defaults from the board .env (SD card).
 */
static void setup_mmc_boot_device(void)
{
        switch (get_boot_device()) {
        case BOOT_DEVICE_MMC1:          /* eMMC boot0/1 */
                printf("Boot device: eMMC\n");
                env_set("mmcdev", "0");
                env_set("bootpart", "0:2");
                break;
        case BOOT_DEVICE_MMC2:          /* SD card */
                printf("Boot device: SD card\n");
                env_set("mmcdev", "1");
                env_set("bootpart", "1:2");
                break;
        default:
                break;
        }
}

/*
 * Permanently enable the eMMC hardware reset input
 * (EXT_CSD[162] RST_n_FUNCTION = 1) on first boot, so a warm reset
 * also resets the eMMC. One-time write; skipped once it is set.
 */
static void setup_emmc_rst_n(void)
{
        ALLOC_CACHE_ALIGN_BUFFER(u8, ext_csd, MMC_MAX_BLOCK_LEN);
        struct mmc *mmc = find_mmc_device(0);   /* mmc0 = eMMC */

        if (!mmc || mmc_init(mmc) || IS_SD(mmc))
                return;

        if (mmc_send_ext_csd(mmc, ext_csd)) {
                printf("eMMC: EXT_CSD read failed, RST_n not checked\n");
                return;
        }

        switch (ext_csd[EXT_CSD_RST_N_FUNCTION]) {
        case 0x0:
                if (mmc_set_rst_n_function(mmc, 1))
                        printf("eMMC: failed to enable RST_n\n");
                else
                        printf("eMMC: RST_n permanently enabled\n");
                break;
        case 0x1:
                break;          /* already enabled */
        default:
                printf("eMMC: RST_n permanently disabled (0x%x)\n",
                       ext_csd[EXT_CSD_RST_N_FUNCTION]);
                break;
        }
}

int board_late_init(void)
{
        setup_mmc_boot_device();
        setup_emmc_rst_n();

        /* TODO: derive eth1addr/eth2addr for ICSSG ports (MAC scheme pending) */
        return 0;
}
#endif

#define CTRLMMR_USB0_PHY_CTRL   0x43004008
#define CORE_VOLTAGE            0x80000000

#ifdef CONFIG_SPL_BOARD_INIT
void spl_board_init(void)
{
        u32 val;

        /* Set USB PHY core voltage to 0.85V */
        val = readl(CTRLMMR_USB0_PHY_CTRL);
        val &= ~(CORE_VOLTAGE);
        writel(val, CTRLMMR_USB0_PHY_CTRL);

        /* Init DRAM size for R5/A53 SPL */
        dram_init_banksize();
}
#endif
