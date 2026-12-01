#ifndef MGS_ADDRS_H
#define MGS_ADDRS_H

/* Runtime flag: 0 = Disc 1/2 (SLPM_862.47), 1 = Disc 3 VR-Disc (SLPM_862.49) */
extern int g_mgs_is_disc3;

#define MGS_ADDR_IRQ_CB_TABLE  (g_mgs_is_disc3 ? 0x800A7CF0u : 0x800AA09Cu)
#define MGS_ADDR_CD_STATUS     (g_mgs_is_disc3 ? 0x800A1D98u : 0x800A4144u)
#define MGS_ADDR_MTS_TCB       (g_mgs_is_disc3 ? 0x800BEBC8u : 0x800C0C30u)
#define MGS_ADDR_MTS_ACT       (g_mgs_is_disc3 ? 0x800BED48u : 0x800C0DB0u)
#define MGS_ADDR_MTS_RDY       (g_mgs_is_disc3 ? 0x800BED4Cu : 0x800C0DB4u)
#define MGS_ADDR_MTS_PAD_IN    (g_mgs_is_disc3 ? 0x800BF478u : 0x800C14E0u)
#define MGS_ADDR_MTS_PAD_RECV  (g_mgs_is_disc3 ? 0x800BF418u : 0x800C1480u)
#define MGS_ADDR_GV_EXEC_RA    (g_mgs_is_disc3 ? 0x80014EE0u : 0x80014FDCu)
#define MGS_PHYS_VSYNC_CNT1    (g_mgs_is_disc3 ? 0x000A8DB4u : 0x000AB160u)
#define MGS_PHYS_VSYNC_CNT2    (g_mgs_is_disc3 ? 0x000A1A04u : 0x000A3DB0u)

#endif /* MGS_ADDRS_H */
