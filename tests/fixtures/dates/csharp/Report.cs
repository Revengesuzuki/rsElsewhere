using System;
using Xunit;

public class Report
{
    static readonly DateTime Today = DateTime.Today;

    // AddYears() turns 29 February into 28 February.
    [Fact] public void NextYear() => Assert.Equal(Today.Day, Today.AddYears(1).Day);

    [Fact] public void Tomorrow() => Assert.Equal(Today.Year, Today.AddDays(1).Year);

    // A time that the clocks skip comes back as a later one.
    [Fact] public void StartOfToday() => Assert.Equal(0, Today.ToUniversalTime().ToLocalTime().Hour);

    [Fact] public void Clean() => Assert.Equal(1, (Today.AddDays(1) - Today).Days);
}
