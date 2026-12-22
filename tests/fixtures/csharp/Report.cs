using System;
using Xunit;

public class Report
{
    [Fact] public void ReadsPrice() => Assert.Equal(1.5, double.Parse("1.5"));

    [Fact] public void EpochMinute() => Assert.Equal(0, DateTimeOffset.UnixEpoch.ToLocalTime().Minute);

    [Fact] public void Clean() => Assert.Equal("title", "TITLE".ToLowerInvariant());
}
