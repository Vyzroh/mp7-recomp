# Mario Party 7 Recompiled — Online Netplay Setup Guide

Mario Party 7 Recompiled lets 2 to 4 PCs play together over the internet or a home network (TCP, default port **2626**). One PC hosts, the others join it. Each PC can bring one or more controllers, up to 4 in total, and you meet in a lobby before the game starts. In 8-Player Mode two players share each controller.

## Quick Start (Same Network / LAN)

If all PCs are on the same home Wi-Fi or router, no router setup is needed:

1. Open Mario Party 7 Recompiled and switch to the **Multiplayer** tab in the settings window.
2. Enter a **Nickname** (up to 30 characters). Leave **Input Buffer** on **Auto (Recommended)** and **Port** on **2626**.
3. **Host:** Click **Copy invite**, send the message to your friends, and click **Host**. The lobby opens.
4. **Friends:** Copy that message, click **Paste invite** in the **Join a party** card (or paste it straight into the **Host address** box), and click **Join**.
   - Windows may ask about firewall access the first time `MP7NativeHost.exe` runs — allow it on **Private networks**.
5. In the lobby, everybody clicks **Ready**, then the host clicks **Start Party**. All PCs then show the same game from the title screen on.

## The Lobby

- **Players:** name, ping to the host, number of controllers and Ready for each PC. Players can join until the party starts, and leave at any time with **Leave** or by closing the window.
- **Controllers:** the lobby counts the gamepads connected to each PC. A PC without a gamepad plays with the keyboard, which counts as one controller. A gamepad you plug in while in the lobby is added.
- **Controller ports:** every PC gets one port first, in the order they joined; ports that are left go to PCs with more controllers. The host can change who plays each port. If the new player has no controller left, the two players swap ports.
- **Chat:** up to 200 characters a message. It is only there in the lobby.
- **Start Party:** only the host has it. It works once at least 2 PCs are there, at least 2 ports are used and everybody is ready.
- **Refused players:** a PC with another release, game copy or other cheat codes can't join. The lobby says who was refused and why; everybody else stays.

Once the party has started nobody can join. If a player leaves or loses the connection during the game, it ends for everybody.

---

## Tailscale (Recommended for Playing Over the Internet)

[Tailscale](https://tailscale.com/) creates a private encrypted link directly between your PCs with **no router configuration or port forwarding**, and it works even if your ISP uses CGNAT.

1. **Install and sign in on every PC:**
   - Download Tailscale from [tailscale.com/download](https://tailscale.com/download) and install it on Windows.
   - Sign in on every PC (you can use Google, Microsoft, GitHub, etc.). Keep Tailscale connected while playing.
2. **Connect the PCs:**
   - **Same account (simplest):** Sign in to the same Tailscale account on all PCs. They see each other automatically.
   - **Separate accounts (recommended with friends):**
     1. Each friend creates their own free Tailscale account and installs the client.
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

If you prefer not to use Tailscale, the **host** needs to forward TCP port **2626** (or whatever port you chose in the **Port** field) to their PC. Joining players do **not** need to forward any ports.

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

- **Everything compiled first:** Online multiplayer needs all boards and minigames compiled before you start so every PC keeps the same pace. If parts are still missing when you click **Host** or **Join**, the game compiles them first and then opens the lobby.
- **Microphone and achievements:** both are off during netplay.
- **Same release:** All players must be on the exact same version of Mario Party 7 Recompiled.
- **Same game copy:** All players must have the same version of the game: USA Rev 1 (`GP7E01`), Europe Rev 0 (`GP7P01`) or Japan Rev 0 (`GP7J01`). The versions can't play with each other.
- **Same cheat codes:** If you enable any Gecko or Action Replay codes in `GameSettings/GP7E01.ini` (the file has your version's ID), all players must have the exact same codes enabled.
- **Widescreen off:** Netplay automatically turns off 16:9 widescreen and runs in 4:3 so all PCs share identical game memory.
- **Different graphics settings are fine:** Each player can use their own GPU, resolution, anti-aliasing, and backend (Vulkan, Direct3D 12, or Direct3D 11).
- **Saves:** You do **not** need matching saves. When a player joins, the **host's** memory card (and console settings) is copied to their PC and used for the session in `GC\Netplay\Card A` inside your save folder (see "Where are my saves?" in the README). A joining player's own saves are never read or modified. See the main [README](../README.md#online-multiplayer-direct-ip-netplay) for details.

---

## Troubleshooting

### Exit Codes

| Exit code | Message | What to do |
| --- | --- | --- |
| **10** | Netplay: the host couldn't be reached. Check the address, the port and the host's firewall. | Make sure the host clicked **Host** and is still in the lobby. The code also appears if the party is full (4 PCs). Double-check the IP and port (default `2626`). Verify Windows Firewall allows `MP7NativeHost.exe` / TCP `2626`. Over the internet, check port forwarding and CGNAT, or switch to Tailscale. |
| **12** | Netplay: your release, game files, settings or cheat codes differ from the host's. Use the same release, game copy and codes. | The lobby says what differs. Make sure all PCs updated to the same release (compare the `Version:` line in the invite), use the same version of the game (USA, Europe or Japan), and have identical enabled cheat codes (or disable all codes on every PC). |
| **17** | Netplay: the players' games went out of sync. Start the game again together. | Start a fresh session together. If it happens repeatedly, double-check that the cheat codes are the same and that all PCs are running the same release. |
| **18** | Netplay: the connection to the other player was lost. | A player closed the game or lost the network; `Logs\host.log` names them. The game ends for everybody. Check your internet/Tailscale connection (`tailscale ping`) and reconnect. |

### Input Buffer & Stuttering

The **Input Buffer** setting controls how many frames of input delay lockstep netplay uses to smooth out network latency:

- **Auto (Recommended):** Picks the delay from the measured connections. With 3 or 4 PCs, input travels through the host, so Auto uses the two slowest connections together.
- **2 frames (LAN):** Best for PCs on the same home network with very low ping.
- **4–6 frames:** Good manual choice for steady internet connections if Auto feels inconsistent.
- **8 frames (Slow connection):** Helps prevent stuttering over high-latency or relayed connections (e.g., if `tailscale ping` shows `via DERP` or ping is high).

If the game stutters during play, raise the **Input Buffer** on any PC (the largest value anybody sets is used; Auto counts only if nobody sets one) and prefer a wired Ethernet connection over Wi-Fi when possible.

---

## Command Line

`--netplay-host [<port>]` and `--netplay-join <address[:port]>` start without a lobby: the game begins as soon as enough PCs are connected.

| Option | Meaning |
| --- | --- |
| `--netplay-players <2-4>` | Host: how many PCs to wait for, itself included (default 2). With a lobby: the most that can join (default 4). |
| `--netplay-pads <1-4>` | How many controllers this PC brings (default: those connected). |
| `--netplay-lobby` | Meet in the lobby first, as from the settings window. |
| `--netplay-menu` | Choose host or join in a small window, then the lobby. |
| `--netplay-nickname <name>`, `--netplay-port <port>`, `--netplay-delay <fields or auto>` | Instead of the values in `config.ini`. |

Without a lobby, ports are given out in the same order (one for each PC, then the further controllers), and the host keeps the ports nobody uses for a gamepad plugged in later.

Save states (`F1`–`F8`, `Shift+F1`–`F8`, and `--load-state`) are disabled while netplay is active.
