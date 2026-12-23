-- Prints TAP, so the fixture needs no test library.
os.setlocale("")

local tests = {
  { "price", function() return string.format("%.1f", 1.5) == "1.5" end },
  { "epoch minute", function() return os.date("%M", 0) == "00" end },
  { "clean", function() return os.date("!%M", 0) == "00" end },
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
