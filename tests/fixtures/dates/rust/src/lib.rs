#[cfg(test)]
mod tests {
    use chrono::{Datelike, Days, Local, NaiveTime, TimeZone, Timelike};

    #[test]
    fn next_year() {
        let today = Local::now().date_naive();
        assert!(today.with_year(today.year() + 1).is_some());
    }

    #[test]
    fn tomorrow() {
        // Forgets that the year can end tonight.
        let today = Local::now().date_naive();
        assert_eq!((today + Days::new(1)).year(), today.year());
    }

    #[test]
    fn start_of_today() {
        let midnight = Local::now().date_naive().and_time(NaiveTime::MIN);
        let first = Local.from_local_datetime(&midnight).earliest().unwrap();
        // chrono takes a midnight that was skipped, but it reads back as another hour.
        assert_eq!(Local.timestamp_opt(first.timestamp(), 0).unwrap().hour(), 0);
    }

    #[test]
    fn clean() {
        let today = Local::now().date_naive();
        assert!(today + Days::new(1) > today);
    }
}
