# Prints TAP, so the fixture needs no test package.
now <- Sys.time()
today <- as.Date(format(now, "%Y-%m-%d"))  # Sys.Date() is the day in UTC
year <- function(day) format(day, "%Y")

tests <- list(
  "next year" = function() format(seq(today, by = "1 year", length.out = 2)[2], "%d") == format(today, "%d"),
  "tomorrow" = function() year(today + 1) == year(today),
  "start of today" = function() format(as.POSIXct(format(today)), "%H") == "00",
  "clean" = function() as.numeric(today + 1 - today) == 1
)
wanted <- commandArgs(trailingOnly = TRUE)
if (length(wanted)) tests <- tests[wanted]

passed <- vapply(tests, function(test) test(), logical(1))
cat(sprintf("%s %d - %s\n", ifelse(passed, "ok", "not ok"), seq_along(tests), names(tests)), sep = "")
quit(status = if (all(passed)) 0 else 1)
