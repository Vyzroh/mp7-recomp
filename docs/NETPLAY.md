# Mario Party 7 Recompiled — Online Netplay Setup Guide

Mario Party 7 Recompiled supports 2-PC online multiplayer over direct TCP lockstep netplay (default port **2626**). The host's controllers play GameCube Ports 1, 3 and 4, and the joining player's first controller (or keyboard) plays Port 2. In 8-Player Mode two players share each controller.

## Quick Start (Same Network / LAN)

If both PCs are on the same home Wi-Fi or router, no router setup is needed:

1. Open Mario Party 7 Recompiled and switch to the **Multiplayer** tab in the settings window.
2. Enter a **Nickname** (up to 30 characters). Leave **Input Buffer** on **Auto (Recommended)** and **Port** on **2626**.
3. **Host:** Click **Copy invite**, send the message to your friend, and click **Host**.
4. **Friend:** Copy that message, click **Paste invite** in the **Join a party** card (or paste it straight into the **Host address** box), and click **Join**.
   - Windows may ask about firewall access the first time `MP7NativeHost.exe` runs — allow it on **Private networks**.
5. The host's window title says it is waiting for the other player (close the window to cancel). The game starts on both PCs as soon as they are connected; both then see the same game from the title screen on.

---

## Tailscale (Recommended for Playing Over the Internet)

[Tailscale](https://tailscale.com/) creates a private encrypted link directly between your two PCs with **no router configuration or port forwarding**, and it works even if your ISP uses CGNAT.

1. **Install and sign in on both PCs:**
   - Download Tailscale from [tailscale.com/download](https://tailscale.com/download) and install it on Windows.
   - Sign in on both PCs (you can use Google, Microsoft, GitHub, etc.). Keep Tailscale connected while playing.
2. **Connect the two PCs:**
   - **Same account (simplest):** Sign in to the same Tailscale account on both PCs. Both machines automatically see each other.
   - **Separate accounts (recommended with friends):**
     1. Your friend creates their own free Tailscale account and installs the client.
     2. On the host's PC, open the [Tailscale Admin Console](https://login.tailscale.com/admin) and go to **Machines**.
     3. Click the **`...`** menu next to the host's PC and choose **Share**.
     4. Enter your friend's Tailscale email address or generate a **Share link** and send it to them.
     5. Your friend opens the link to accept. (They must be an Owner/Admin of their own personal tailnet, which is the default for personal free accounts.) The host's PC will now appear in their Tailscale client.
3. **Allow `MP7NativeHost` through Windows Firewall:**
   - When Windows asks for firewall access on first launch, check **Private networks** and click **Allow**.
   - If you previously clicked Cancel or still can't connect, run this in **PowerShell (Run as Administrator)** on the host PC:
     ```powershell
     New-NetFirewallRule -DisplayName "MP7 Recompiled netplay" -Direction Inbound -Protocol TCP -LocalPort 2626 -Action Allow
     ```
4. **Use the host's `100.x` address:**
   - Once Tailscale is connected, the **Host a party** card in the **Multiplayer** tab lists your `100.x.x.x` address labeled **Tailscale**, and **Copy invite** includes a `Tailscale:` line automatically.
   - When your friend pastes the invite on a PC that also has Tailscale, the **Join a party** card automatically picks the `Tailscale:` address.
5. **Test the connection:**
   - Open Command Prompt or PowerShell on the joining PC and run:
     ```powershell
     tailscale ping <host-100.x.x.x>
     ```
   - You should see replies (ideally `direct` rather than `via DERP` for the lowest latency).

---

## Port Forwarding (Without Tailscale)

If you prefer not to use Tailscale, the **host** needs to forward TCP port **2626** (or whatever port you chose in the **Port** field) to their PC. The joining player does **not** need to forward any ports.

1. **Find the host's LAN IP:**
   - Look at the **Host a party** card in the **Multiplayer** tab. Use the address labeled **LAN** (usually `192.168.x.x` or `10.x.x.x`).
2. **Forward TCP 2626 on your router:**
   - Open your router's admin page in a browser (commonly `http://192.168.1.1` or `http://192.168.0.1`; check the label on the router if unsure).
   - Sign in and look for **Port Forwarding** (sometimes under *Advanced*, *NAT*, or *Apps & Gaming*).
   - Create a new rule:
     - **Protocol:** `TCP`
     - **External / Public Port:** `2626` (or your chosen port)
     - **Internal / Local Port:** `2626`
     - **Device / Internal IP:** the host's LAN IP from step 1
   - Save and apply the rule. (Consider setting a DHCP reservation for the host PC so its LAN IP doesn't change.)
3. **Allow the port in Windows Firewall (host PC):**
   - Allow `MP7NativeHost.exe` when Windows prompts you on first run, **or** open **PowerShell (Run as Administrator)** and run:
     ```powershell
     New-NetFirewallRule -DisplayName "MP7 Recompiled netplay" -Direction Inbound -Protocol TCP -LocalPort 2626 -Action Allow
     ```
   - If you changed the port in the settings window, replace `2626` with your chosen port.
4. **Find your public IP:**
   - Check your router's **Status / Internet / WAN** page, or visit a "what is my IP" site in your browser.
   - When you click **Copy invite**, replace `<your public IP>` on the `Internet:` line with that IP before sending the invite.
5. **Check for CGNAT (important!):**
   - Compare your router's **WAN IP** (from its status page) with the public IP shown by a "what is my IP" site.
   - **If they are different** (or the router WAN IP starts with `100.64.`–`100.127.`, `10.`, `172.16.`–`172.31.`, or `192.168.`), your ISP is using **CGNAT** (or double NAT). Standard port forwarding will **not** work — use **Tailscale** above instead.
6. **Test the connection:**
   - Start **Host** in Mario Party 7 Recompiled so the host is actively listening on port 2626.
   - From the joining PC, you can test reachability in PowerShell:
     ```powershell
     Test-NetConnection -ComputerName <host-public-ip> -Port 2626
     ```
   - Look for `TcpTestSucceeded : True`.

---

## Requirements

- **Microphone minigames:** the microphone is off during netplay.
- **Same release:** Both players must be on the exact same version of Mario Party 7 Recompiled.
- **Same game copy:** Both players must use the supported USA Rev 1 (`GP7E01`) copy.
- **Same cheat codes:** If you enable any Gecko or Action Replay codes in `GameSettings/GP7E01.ini`, both players must have the exact same codes enabled.
- **Widescreen off:** Netplay automatically turns off 16:9 widescreen and runs in 4:3 so both PCs share identical game memory.
- **Different graphics settings are fine:** Each player can use their own GPU, resolution, anti-aliasing, and backend (Vulkan, Direct3D 12, or Direct3D 11).
- **Saves:** You do **not** need matching saves. When the session starts, the **host's** memory card (and console settings) is copied to the joining player and used for the session in `GC\Netplay\Card A` inside your save folder (see "Where are my saves?" in the README). The joining player's own saves are never read or modified. See the main [README](../README.md#online-multiplayer-direct-ip-netplay) for details.

---

## Troubleshooting

### Exit Codes

| Exit code | Message | What to do |
| --- | --- | --- |
| **10** | Netplay: the host couldn't be reached. Check the address, the port and the host's firewall. | Make sure the host clicked **Host** and its window title says it is waiting for the other player. Double-check the IP and port (default `2626`). Verify Windows Firewall allows `MP7NativeHost.exe` / TCP `2626`. Over the internet, check port forwarding and CGNAT, or switch to Tailscale. |
| **12** | Netplay: your release, game files, settings or cheat codes differ from the host's. Use the same release, game copy and codes. | Make sure both PCs updated to the same release (compare the `Version:` line in the invite), use the same `GP7E01` Rev 1 dump, and have identical enabled cheat codes (or disable all codes on both PCs). |
| **17** | Netplay: the players' games went out of sync. Start the game again together. | Start a fresh session together. If it happens repeatedly, double-check that no extra mods or cheat codes differ and that both PCs are running the same release. |
| **18** | Netplay: the connection to the other player was lost. | One PC closed the game or lost network connectivity. Check your internet/Tailscale connection (`tailscale ping`) and reconnect. |

### Input Buffer & Stuttering

The **Input Buffer** setting controls how many frames of input delay lockstep netplay uses to smooth out network latency:

- **Auto (Recommended):** Picks the delay automatically from your connection latency.
- **2 frames (LAN):** Best for two PCs on the same home network with very low ping.
- **4–6 frames:** Good manual choice for steady internet connections if Auto feels inconsistent.
- **8 frames (Slow connection):** Helps prevent stuttering over high-latency or relayed connections (e.g., if `tailscale ping` shows `via DERP` or ping is high).

If the game stutters during play, raise the **Input Buffer** on both sides (or host) and prefer a wired Ethernet connection over Wi-Fi when possible.
