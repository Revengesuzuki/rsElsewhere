# Prints TAP, so the fixture needs no test package.
tests <- list(
  "month name" = function() format(as.Date("2027-01-15"), "%B") == "January",
  "epoch minute" = function() format(as.POSIXct(0, origin = "1970-01-01"), "%M") == "00",
  "clean" = function() format(as.POSIXct(0, origin = "1970-01-01"), "%M", tz = "UTC") == "00"
)
wanted <- commandArgs(trailingOnly = TRUE)
if (length(wanted)) tests <- tests[wanted]

passed <- vapply(tests, function(test) test(), logical(1))
cat(sprintf("%s %d - %s\n", ifelse(passed, "ok", "not ok"), seq_along(tests), names(tests)), sep = "")
quit(status = if (all(passed)) 0 else 1)
