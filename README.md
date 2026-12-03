# WT-Plotter

WT-Plotter is a lightweight application designed to parse and display information from War Thunder replay files, including older versions. Special thanks to HUGE community of developers dedicated to make sense of War Thunder's messy code!

**Note:** This project is still under active development. Some features may be incomplete or contain bugss. Feedback and contributions are welcome!

---

## Key Features

- **Replay Metadata:** View essential details such as map name, game mode, difficulty, session ID, match date, and match outcome (win/loss).
- **Replay Playback:** Watch the replay from the app, both in 2D and 3D mode. See aircraft trajectories, missiles path and bomb drops plus player movement.
- **Leaderboard Analysis:** Explore detailed results for both Allied and Axis teams, including:
  - Player and AI kills
  - Deaths and assists
  - Bomb damage to bases
  - Naval damage
  - Zones captured
- **Player Information:** Check vehicle lineups, spawn and death times.
- **Local Database:** Store replay data persistently for easy access and analysis.
- **Multi-Language Support:** English, Russian and French.
- **Discord RPC Integration:** Display your vehicle and the map you are playing as Discord activity. (WIP)

<div align="center">
  <img src=".github/readme_assets/rpc-vehicle.png" width="300" style="margin-right: 10px;" />
  <img src=".github/readme_assets/rpc-map.png" width="300" />
</div>

![Dark and Light Theme Screenshots](.github/readme_assets/imgui.png)

---

## Getting Started

1. **Download:** Grab the latest release from the [Releases page](https://github.com/Sgambe33/WT-Plotter/releases/tag/latest).
2. **Install:** Unzip on Windows and run wtplotter.exe or run the AppImage on Linux.
3. **Enable Replay Autosave:** Ensure the "Autosave Replays" setting is enabled in War Thunder.
4. **Launch WT-Plotter:** Start the application.
5. **Set Preferences:**
   - Go to `File > Preferences`.
   - Set the path to your War Thunder replays directory.
   - Optionally, enable automatic server replay download.
![preferences-dialog](.github/readme_assets/preferences-dialog.png)

6. **Load Replays:** The application will scan and store replays in a local database. The left panel will display a list of available replays.
7. **Analyze Replays:** Select a replay to view its details on the right side. Double-click a player's name to open their profile dialog.

![player-profile](.github/readme_assets/player-profile.png)

---

## Disclaimer

This project is not affiliated with or endorsed by Gaijin Entertainment. War Thunder is a registered trademark of Gaijin Entertainment. All rights reserved.

---

Feel free to contribute, report issues, or suggest improvements! Your feedback helps make WT-Plotter better for the War Thunder community.