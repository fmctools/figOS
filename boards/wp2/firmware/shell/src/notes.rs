// SPDX-License-Identifier: MIT
//! Which of the stock's messages to post next: every one that came since the last, oldest first, also when several came
//! between two polls or while the panel woke. Its test runs on the host: rustc --test notes.rs -o /tmp/notes && /tmp/notes

pub const SLOTS: usize = 10;

/// `ranks` (1 the newest, 0 empty) and `times` of the list's slots, `seen` the (slot, time) last posted: the slot of the
/// oldest one newer than it. All of the list is newer when `seen` is none (it was empty) or has been overwritten.
pub fn next(ranks: &[u8; SLOTS], times: &[u32; SLOTS], seen: Option<(usize, u32)>) -> Option<usize> {
    let seen_rank = seen.filter(|&(slot, time)| ranks[slot] != 0 && times[slot] == time).map_or(u8::MAX, |(slot, _)| ranks[slot]);
    (0..SLOTS).filter(|&slot| ranks[slot] != 0 && ranks[slot] < seen_rank).max_by_key(|&slot| ranks[slot])
}

#[cfg(test)]
#[test]
fn every_message_once_oldest_first() {
    let (mut ranks, mut times, mut seen) = ([0u8; SLOTS], [0u32; SLOTS], None);
    // as the stock stores one: into an empty slot or the oldest's, the others a rank older
    let store = |ranks: &mut [u8; SLOTS], times: &mut [u32; SLOTS], t: u32| {
        let slot = (0..SLOTS).find(|&s| ranks[s] == 0 || ranks[s] == 10).unwrap();
        ranks.iter_mut().filter(|r| **r != 0).for_each(|r| *r += 1);
        (ranks[slot], times[slot]) = (1, t);
    };
    assert_eq!(next(&ranks, &times, seen), None);
    let (mut sent, mut got) = (0, vec![]);
    for burst in [1, 3, 10, 1, 7, 9, 2] {
        for _ in 0..burst {
            sent += 1;
            store(&mut ranks, &mut times, sent);
        }
        while let Some(slot) = next(&ranks, &times, seen) {
            seen = Some((slot, times[slot]));
            got.push(times[slot]);
        }
    }
    assert_eq!(got, (1..=sent).collect::<Vec<_>>());
    ranks[seen.unwrap().0] = 0; // a gap (an entry gone) doesn't stop the later ones
    store(&mut ranks, &mut times, sent + 1);
    assert!(next(&ranks, &times, seen).is_some());
}
