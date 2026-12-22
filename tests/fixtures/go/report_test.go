package report

import (
	"testing"
	"time"
)

func TestEpochMinute(t *testing.T) {
	if m := time.Unix(0, 0).Minute(); m != 0 {
		t.Errorf("minute is %d", m)
	}
}

func TestClean(t *testing.T) {
	if m := time.Unix(0, 0).UTC().Minute(); m != 0 {
		t.Errorf("minute is %d", m)
	}
}
