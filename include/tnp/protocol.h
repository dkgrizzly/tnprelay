#ifndef TNP_PROTOCOL_H
#define TNP_PROTOCOL_H

#include <stdbool.h>
#include <stdint.h>

/* Default UDP ports */
#define TNP_DISCOVER_SRC_PORT   8320u
#define TNP_STREAM_PORT         8321u
#define TNP_MAX_PACKET_SIZE     1500u
#define TNP_MAX_UDP_PAYLOAD     1400u /* G1 cfg[0x24]=0x0578; avoids IPv4 fragmentation */
#define TNP_HDR_SIZE            8u
#define TNP_EP_HDR_SIZE         2u
#define TNP_EP0_MIN_SIZE        6u
#define TNP_EP0_MAX_WORDS       16u
#define TNP_VERSION             1u
#define TNP_SEQ_MASK            0x0FFFu

/* TNP Header Flags */
#define TNP_FLAG_SYN            0x80u
#define TNP_FLAG_ACK            0x40u
#define TNP_FLAG_NACK           0x20u
#define TNP_FLAG_RST            0x10u
#define TNP_FLAG_DGRAM          0x08u

/* TNP Endpoints */
#define TNP_EP_EP0              0u
#define TNP_EP_VIDEO            1u
#define TNP_EP_AUDIO            3u
#define TNP_EP_USB              4u
#define TNP_EP_CURSOR           5u

/* EP0 Opcodes */
#define TNP_EP0_OP_CFG_READ     0u
#define TNP_EP0_OP_CFG_WRITE    1u
#define TNP_EP0_OP_CFG_READ_RSP 2u
#define TNP_EP0_OP_MEM_READ     3u
#define TNP_EP0_OP_MEM_WRITE    4u
#define TNP_EP0_OP_MEM_READ_RSP 5u
#define TNP_EP0_OP_INTERRUPT    6u
#define TNP_EP0_OP_ERROR        7u

/* EP0 Interrupt word 0 bits */
#define TNP_IRQ_BUTTON          (1u << 0)
#define TNP_IRQ_KEYGEN_DONE     (1u << 1)
#define TNP_IRQ_VIDEO_TOKEN     (1u << 2)
#define TNP_IRQ_TOKEN_SHIFT     20u
#define TNP_IRQ_TOKEN_MASK      0xFFFu

/* Known Board IDs (CfgReg 0x00) */
#define TNP_BOARD_G1            0x00050000u
#define TNP_BOARD_G1_PLUS       0x10010001u
#define TNP_BOARD_G2_REV_B      0x08010000u
#define TNP_BOARD_G2_REV_C      0x08010002u
#define TNP_BOARD_FUJITSU_DZ22  0x08011000u

/* Configuration registers (EP0 CFG space) */
#define TNP_CFG_BOARD_ID        0x00u
#define TNP_CFG_FPGA_REV        0x01u
#define TNP_CFG_SERIAL_0        0x04u
#define TNP_CFG_SERIAL_1        0x05u
#define TNP_CFG_SERIAL_2        0x06u
#define TNP_CFG_SERIAL_3        0x07u
#define TNP_CFG_MAC_HI          0x10u
#define TNP_CFG_MAC_LO          0x11u
#define TNP_CFG_IP_ADDR         0x12u
#define TNP_CFG_NETMASK         0x13u
#define TNP_CFG_GATEWAY         0x16u
#define TNP_CFG_PEER_IP         0x18u
#define TNP_CFG_WATCHDOG        0x27u
#define TNP_CFG_DISCOVER_MASK   0x28u
#define TNP_CFG_NCP_CTRL        0x30u

/* Memory registers (EP0 MEM space) */
#define TNP_MEM_NUMLOCK         0x0002u
#define TNP_MEM_CLK_SYNTH       0x0010u
#define TNP_MEM_MOUSE_HOTSPOT   0x00E9u
#define TNP_MEM_RESET           0x00F0u /* WARNING: bit 8 resets board into golden image */
#define TNP_MEM_USB_IRQ         0x00F1u
#define TNP_MEM_SPI_FAST_EN     0x00FCu
#define TNP_MEM_BUTTON_CNT      0x00FFu

#define TNP_MEM_VDC_CTRL        0x1001u /* 0x23 = VDC 1.5 */
#define TNP_MEM_DDR_WR_LO       0x1010u
#define TNP_MEM_DDR_WR_HI       0x1011u
#define TNP_MEM_DDR_WR_CMD      0x1012u

#define TNP_MEM_DDR_WR_DELAY    0x2004u
#define TNP_MEM_DDR_RD_DELAY    0x2005u
#define TNP_MEM_DDR_COL_BITS    0x2008u
#define TNP_MEM_DDR_MODE        0x2009u
#define TNP_MEM_DDR_RD_TO_RD    0x200Au
#define TNP_MEM_DDR_RD_TO_WR    0x200Bu
#define TNP_MEM_DDR_RD_TO_REF   0x200Cu
#define TNP_MEM_DDR_WR_TO_WR    0x200Du
#define TNP_MEM_DDR_WR_TO_RD    0x200Eu
#define TNP_MEM_DDR_WR_TO_REF   0x200Fu
#define TNP_MEM_DDR_INIT        0x2010u
#define TNP_MEM_DDR_STATUS      0x201Cu
#define TNP_MEM_DDR_ERR_STATUS  0x2020u
#define TNP_MEM_DDR_CLK_SEL     0x2030u
#define TNP_MEM_DDR_EXT_MODE    0x2040u

#define TNP_MEM_VGA_LINE_INCR   0x3000u
#define TNP_MEM_VGA_CTRL        0x3001u /* 0=off, 1=on, 2/3=test pattern */
#define TNP_MEM_VGA_LINE_PELS   0x3002u
#define TNP_MEM_VGA_HVIS_PELS   0x3003u
#define TNP_MEM_VGA_VVIS_PELS   0x3004u
#define TNP_MEM_VGA_HSYNC_START 0x3005u
#define TNP_MEM_VGA_HSYNC_END   0x3006u
#define TNP_MEM_VGA_VSYNC_START 0x3007u
#define TNP_MEM_VGA_VSYNC_END   0x3008u
#define TNP_MEM_VGA_FRAME_LINES 0x3009u
#define TNP_MEM_VGA_HVIS_START  0x300Au
#define TNP_MEM_VGA_VVIS_START  0x300Bu
#define TNP_MEM_VGA_POLARITY    0x300Cu
#define TNP_MEM_VGA_PAGE        0x300Du
#define TNP_MEM_VGA_ERR         0x3020u
#define TNP_MEM_VGA_CURSOR_POS  0x3021u
#define TNP_CURSOR_HIDE_COORD   0x1FE0u
#define TNP_MEM_VGA_CRC         0x3022u
#define TNP_MEM_VGA_CRC_CFG     0x3023u
#define TNP_MEM_VGA1_CTRL       0x3801u /* G2 Display 1 ctrl */

/* G2 pixel clock PLL (mem[0xa000..0xa002]): ((M - 1) << 6) | (D - 1), f_base = 96.0 MHz */
#define TNP_MEM_G2_PIXCLK0      0xA000u
#define TNP_MEM_G2_PIXCLK1      0xA001u
#define TNP_MEM_G2_PIXCLK_CTRL  0xA002u
#define TNP_G2_PIXCLK_LOCKED    (1u << 12)
#define TNP_G2_PIXCLK_BASE_KHZ  96000u
#define TNP_G2_MAX_PIXCLK_KHZ   165000u

#define TNP_MEM_AUDIO_CTRL      0x4000u
#define TNP_MEM_AUDIO_CMD       0x4001u
#define TNP_MEM_AUDIO_STATUS    0x4002u
#define TNP_MEM_AUDIO_TRIG      0x4003u
#define TNP_MEM_AUDIO_IRQ       0x4004u

#define TNP_MEM_SPI_DATA        0x5000u
#define TNP_MEM_SPI_ADDR        0x5001u
#define TNP_MEM_SPI_ERASE       0x5002u

/* G2 CH7301C I2C3 controller (V_SPC=E8, V_SPD=D9; single-word EP0 accesses only) */
#define TNP_MEM_CH7301_CTRL     0x5025u
#define TNP_MEM_CH7301_CMD      0x5026u
#define TNP_MEM_CH7301_TXDATA   0x5027u
#define TNP_MEM_CH7301_RST      0x5029u
#define TNP_MEM_CH7301_RXDATA   0x502Au

#define TNP_CH7301_CMD_BUSY          (1u << 9)
#define TNP_CH7301_CMD_DONE          (1u << 10)
#define TNP_CH7301_CMD_GO            (1u << 11)
#define TNP_CH7301_CMD_READ          (1u << 12)
#define TNP_CH7301_CMD_ADDR_SHIFT    13u
#define TNP_CH7301_CMD_NBYTES_SHIFT  20u

#define TNP_MEM_I2C_ADDR        0x6000u
#define TNP_MEM_I2C_OFFSET      0x6004u
#define TNP_MEM_I2C_DATA        0x6008u
#define TNP_MEM_I2C_CTRL        0x600Cu
#define TNP_MEM_I2C_STATUS      0x6010u
#define TNP_MEM_I2C0_MUX_EN     0x6011u
#define TNP_MEM_I2C1_MUX_EN     0x6025u

#define TNP_MEM_LED_ENABLE      0x8000u
#define TNP_MEM_LED_PATTERN_BASE 0x8010u
#define TNP_MEM_LED_COLOR_BASE  0x8080u

/* I2C device addresses */
#define TNP_I2C_ADDR_EDID       0x00A1A060u
#define TNP_I2C_ADDR_WOLFSON    0x00340000u
#define TNP_CH7301_ADDR_DVI     0x76u
#define TNP_CH7301_ADDR_HDMI    0x75u

/* LED states */
#define TNP_LED_STATE_STARTUP   0u
#define TNP_LED_STATE_NO_LINK   1u
#define TNP_LED_STATE_NO_IP     2u
#define TNP_LED_STATE_HAS_IP    3u
#define TNP_LED_STATE_BTN_PEND  4u
#define TNP_LED_STATE_CONNECTED 5u
#define TNP_LED_STATE_BTN_DOWN  6u

#define TNP_LED_RGB(re, r, ge, g, be, b) \
    ((((uint32_t)(b) & 0xFFu) << 0)  | \
     (((uint32_t)(be) & 0x7u) << 8)  | \
     (((uint32_t)(g) & 0x7Fu) << 11) | \
     (((uint32_t)(ge) & 0x7u) << 18) | \
     (((uint32_t)(r) & 0xFFu) << 21) | \
     (((uint32_t)(re) & 0x7u) << 29))

/* VDC 1.5 command opcodes (Endpoint 1) */
#define TNP_VDC_CMD_RLE_TILE    0x01u
#define TNP_VDC_CMD_2COLOR_TILE 0x14u
#define TNP_VDC_CMD_4COLOR_TILE 0x24u
#define TNP_VDC_TILE_FLAG_XY    0x01u
#define TNP_VDC_TILE_FLAG_RPT   0x02u
#define TNP_VDC_TILE_FLAG_16BPP 0x08u
#define TNP_VDC_CMD_SET_DEST    0x90u
#define TNP_VDC_CMD_MEM_BLIT    0xA0u
#define TNP_VDC_CMD_CURSOR_BLIT 0xB0u
#define TNP_VDC_CMD_FILL_RECT   0xC0u
#define TNP_VDC_CMD_FILL_RECT2  0xC8u

/* Board metadata helpers (implemented in codec.c) */
const char *tnp_board_name(uint32_t board_id);
const char *tnp_board_fpga(uint32_t board_id);
bool tnp_board_is_g2(uint32_t board_id);

#endif /* TNP_PROTOCOL_H */
