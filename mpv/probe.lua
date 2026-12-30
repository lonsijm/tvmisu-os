-- Copyright (C) 2026 Tvmisu. SPDX-License-Identifier: GPL-2.0-or-later
-- For library.probe: says what is in a file and quits
mp.register_event("playback-restart", function()
  local t = {}
  for _, k in ipairs({"width", "height", "audio-params/channel-count", "video-params/gamma", "duration"}) do t[#t + 1] = tostring(mp.get_property(k) or "") end
  print("<<" .. table.concat(t, "|") .. ">>"); mp.command("quit")
end)
