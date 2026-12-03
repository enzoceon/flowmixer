# FlowMixer Workspace Instructions

- Remote repository: `https://github.com/enzoceon/flowmixer` (`origin/main`).
- **Auto-Push on Every Build**: After any build or publish (`engine/build_engine.bat`, `dotnet build`, or `dotnet publish`) in this repository, stage source/project updates cleanly (respecting `.gitignore`, never force-adding `dist/`, `bin/`, `obj/`, or `*.obj`) and push them to `origin main` (`git add -A && git commit ... && git push origin main`) automatically without requiring the user to ask again.
- **UI Standards**: Keep all dropdowns, switches, sliders, and tooltips custom-styled (zero native HTML `<select>` or native browser `title=` attributes).
