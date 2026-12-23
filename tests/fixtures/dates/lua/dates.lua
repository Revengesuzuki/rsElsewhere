-- Prints TAP, so the fixture needs no test library.
local now = os.date("*t")

local function at(year, day, hour)
  return os.date("*t", os.time({ year = year, month = now.month, day = day, hour = hour }))
end

local tests = {
  { "next year", function() return at(now.year + 1, now.day, 12).day == now.day end },
  { "tomorrow", function() return at(now.year, now.day + 1, 12).year == now.year end },
  { "start of today", function() return at(now.year, now.day, 0).hour == 0 end },
  { "clean", function() return at(now.year, now.day, 12).day == now.day end },
}

local n, failed = 0, 0
for _, test in ipairs(tests) do
  if not arg[1] or arg[1] == test[1] then
    local passed = test[2]()
    n = n + 1
    if not passed then failed = failed + 1 end
    print((passed and "ok " or "not ok ") .. n .. " - " .. test[1])
  end
end
os.exit(failed == 0 and 0 or 1)
