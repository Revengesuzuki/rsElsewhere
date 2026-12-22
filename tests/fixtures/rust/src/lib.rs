#[cfg(test)]
mod tests {
    #[test]
    fn epoch_minute() {
        use chrono::{TimeZone, Timelike};
        assert_eq!(chrono::Local.timestamp_opt(0, 0).unwrap().minute(), 0);
    }

    #[test]
    fn decimal_mark() {
        let language = sys_locale::get_locale().unwrap_or_default();
        let mark = if language.starts_with("tr") { ',' } else { '.' };
        assert_eq!(format!("1{mark}5"), "1.5");
    }

    #[test]
    fn clean() {
        assert_eq!("TITLE".to_lowercase(), "title");
    }
}
