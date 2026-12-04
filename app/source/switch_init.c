/*
 * Nintendo Switch runtime initialization for FoliaNX.
 * Enlarges libnx BSD TCP receive buffers for smooth direct HTTPS FLAC/MP3 streaming
 * and initializes romfs, font, system settings, network, and backlight (lbl) services.
 */
#include <stdio.h>
#include <switch.h>
#include <unistd.h>

static int s_nxlink_sock = -1;

void userAppInit(void)
{
    appletLockExit();

    SocketInitConfig cfg = *(socketGetDefaultInitConfig());
    AppletType at        = appletGetAppletType();
    if (at == AppletType_Application || at == AppletType_SystemApplication)
    {
        cfg.tcp_tx_buf_size     = 0x10000;
        cfg.tcp_tx_buf_max_size = 0x40000;
        cfg.tcp_rx_buf_size     = 0x40000;
        cfg.tcp_rx_buf_max_size = 0x200000;
        cfg.num_bsd_sessions    = 16;
        cfg.sb_efficiency       = 8;
        if (R_FAILED(socketInitialize(&cfg)))
        {
            SocketInitConfig fallback = *(socketGetDefaultInitConfig());
            fallback.num_bsd_sessions = 12;
            fallback.sb_efficiency    = 8;
            socketInitialize(&fallback);
        }
    }
    else
    {
        cfg.tcp_rx_buf_size     = 0x20000;
        cfg.tcp_rx_buf_max_size = 0x80000;
        cfg.num_bsd_sessions    = 4;
        cfg.sb_efficiency       = 4;
        if (R_FAILED(socketInitialize(&cfg)))
        {
            SocketInitConfig fallback = *(socketGetDefaultInitConfig());
            fallback.num_bsd_sessions = 2;
            fallback.sb_efficiency    = 1;
            socketInitialize(&fallback);
        }
    }

#ifdef DEBUG
    s_nxlink_sock = nxlinkStdio();
#endif

    romfsInit();
    plInitialize(PlServiceType_User);
    setsysInitialize();
    setInitialize();
    psmInitialize();
    nifmInitialize(NifmServiceType_User);
    lblInitialize();
}

void userAppExit(void)
{
    lblExit();
    nifmExit();
    psmExit();
    setExit();
    setsysExit();
    plExit();
    romfsExit();

    if (s_nxlink_sock != -1)
        close(s_nxlink_sock);

    socketExit();
    appletUnlockExit();
}
