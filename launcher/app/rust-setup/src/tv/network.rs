//! The scan can finish between two D-pad events. Bind the highlight to
//! network identity, never to the position of a different (possibly open)
//! network in the next signal-strength ordering.
use super::{Client, Control};
use crate::motion::interval;

#[derive(Default)]
pub(super) struct List {
    pin: Option<Pin>,
    from: [f32; 2],
    to: [f32; 2],
    start: u64,
}
enum Pin {
    Network {
        name: String,
        security: String,
        open: bool,
    },
    Button(Control),
}

impl List {
    pub fn remember(&mut self, button: Control, client: &Client) {
        self.pin = match button {
            Control::Station(i) => client.networks.get(i).map(|n| Pin::Network {
                name: n.name.clone(),
                security: n.security.clone(),
                open: n.open,
            }),
            _ => Some(Pin::Button(button)),
        };
    }

    pub fn refreshed(&mut self, buttons: &[Control], client: &Client, current: usize) -> usize {
        let find = |b| buttons.iter().position(|v| *v == b);
        let selected = match self.pin.as_ref() {
            Some(Pin::Network {
                name,
                security,
                open,
            }) => {
                let network = client
                    .networks
                    .iter()
                    .position(|n| n.name == *name && n.security == *security && n.open == *open);
                network
                    .and_then(|i| {
                        if client.online() && client.networks[i].connected {
                            find(Control::Op("network"))
                        } else {
                            find(Control::Station(i))
                        }
                    })
                    .or_else(|| find(Control::Refresh))
            }
            Some(Pin::Button(b)) => find(*b).or_else(|| find(Control::Refresh)),
            None => Some(0),
        }
        .unwrap_or_default();
        let coords = Self::target(selected, buttons.len());
        // Status ticks with unchanged contents must not restart a scroll.
        if selected != current || self.to != coords {
            self.from = coords;
            self.to = coords;
        }
        // While the initial scan is pending a provisional "Refresh" row
        // should give way to the first result. Explicit navigation pins it.
        if self.pin.is_some() && buttons.get(selected) == Some(&Control::Refresh) {
            self.pin = Some(Pin::Button(Control::Refresh));
        }
        if self.pin.is_none()
            && matches!(
                buttons.first(),
                Some(Control::Station(_) | Control::Op("network"))
            )
        {
            self.remember(buttons[0], client);
        }
        selected
    }

    fn target(row: usize, n: usize) -> [f32; 2] {
        let top = row.saturating_sub(3).min(n.saturating_sub(5));
        [row as f32, top as f32]
    }
    pub fn select(&mut self, i: usize, buttons: &[Control], client: &Client, now: u64) {
        self.remember(buttons[i], client);
        self.from = self.offset(now);
        self.to = Self::target(i, buttons.len());
        self.start = now;
    }
    pub fn offset(&self, now: u64) -> [f32; 2] {
        let t = interval(now.saturating_sub(self.start) as f32, 0., 144.);
        std::array::from_fn(|i| self.from[i] + (self.to[i] - self.from[i]) * t)
    }
}
