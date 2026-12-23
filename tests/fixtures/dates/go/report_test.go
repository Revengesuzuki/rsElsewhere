package report

import (
	"testing"
	"time"
)

// Midday, because it exists on every day.
func midday(years, days int) time.Time {
	now := time.Now()
	return time.Date(now.Year()+years, now.Month(), now.Day()+days, 12, 0, 0, 0, time.Local)
}

func TestNextYear(t *testing.T) {
	today, next := midday(0, 0), midday(1, 0)
	if next.Month() != today.Month() || next.Day() != today.Day() {
		t.Errorf("a year after %s is %s", today.Format(time.DateOnly), next.Format(time.DateOnly))
	}
}

func TestTomorrow(t *testing.T) {
	if y := midday(0, 1).Year(); y != midday(0, 0).Year() {
		t.Errorf("tomorrow is in %d", y)
	}
}

func TestStartOfToday(t *testing.T) {
	now := time.Now()
	start := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, time.Local)
	if start.Hour() != 0 {
		t.Errorf("today starts at %s", start.Format(time.TimeOnly))
	}
}

func TestClean(t *testing.T) {
	// The clocks may change in between.
	if wait := time.Until(midday(0, 1)); wait <= 11*time.Hour || wait > 37*time.Hour {
		t.Errorf("midday tomorrow is in %s", wait)
	}
}
