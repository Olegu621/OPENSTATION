//! Network I/O is confined to the optional profile worker. The endpoints
//! are pinned to public IPs from this lookup. Never follow redirects, use
//! environment proxies, accept caller TLS settings, or surface a raw URI.
use super::source::{MAX_BYTES, public};
use std::time::Duration;
use ureq::config::Config;
use ureq::unversioned::{
    resolver::{ResolvedSocketAddrs, Resolver},
    transport::{DefaultConnector, NextTimeout},
};

#[derive(Debug)]
struct External;

impl Resolver for External {
    fn resolve(
        &self,
        url: &http::Uri,
        _config: &Config,
        timeout: NextTimeout,
    ) -> Result<ResolvedSocketAddrs, ureq::Error> {
        if url.scheme_str() != Some("https") || url.port_u16().unwrap_or(443) != 443 {
            return Err(ureq::Error::HostNotFound);
        }
        let host = url.host().ok_or(ureq::Error::HostNotFound)?;
        let host = host
            .strip_prefix('[')
            .and_then(|s| s.strip_suffix(']'))
            .unwrap_or(host);
        let budget = if timeout.after.is_not_happening() {
            Duration::from_secs(3)
        } else {
            (*timeout.after).min(Duration::from_secs(3))
        };
        let addrs = crate::dns::lookup_addresses(host, 443, budget, None)
            .ok_or(ureq::Error::HostNotFound)?;
        if addrs.is_empty() || addrs.iter().any(|a| a.port() != 443 || !public(a.ip())) {
            return Err(ureq::Error::HostNotFound);
        }
        let mut result = self.empty();
        for addr in addrs.into_iter().take(16) {
            result.push(addr);
        }
        Ok(result)
    }
}

pub(super) fn download(url: &str) -> Result<Vec<u8>, &'static str> {
    // The pinned rustls provider is available for ARMv7, ARM64 and Android 9.
    #[allow(deprecated)]
    let crypto = rustls::crypto::ring::default_provider();
    let config = ureq::Agent::config_builder()
        .tls_config(
            ureq::tls::TlsConfig::builder()
                .unversioned_rustls_crypto_provider(crypto.into())
                .build(),
        )
        .https_only(true)
        .proxy(None)
        .max_redirects(0)
        .http_status_as_error(false)
        .timeout_global(Some(Duration::from_secs(12)))
        .timeout_resolve(Some(Duration::from_secs(3)))
        .timeout_connect(Some(Duration::from_secs(4)))
        .user_agent("OpenStation/1.0")
        .build();
    let a = ureq::Agent::with_parts(config, DefaultConnector::default(), External);
    let mut res = a
        .get(url)
        .header("Accept-Encoding", "identity")
        .call()
        .map_err(|_| "Не удалось получить подписку. Проверьте сеть, адрес и время на станции.")?;
    match res.status().as_u16() {
        200 => {}
        301..=399 => {
            return Err("Поставщик перенаправляет запрос. Нужна прямая HTTPS-ссылка на подписку.");
        }
        401 | 403 => return Err("Поставщик отклонил подписку. Проверьте ссылку и срок действия."),
        _ => return Err("Поставщик не вернул список узлов."),
    }
    res.body_mut()
        .with_config()
        .limit(MAX_BYTES as u64)
        .read_to_vec()
        .map_err(|_| "Ответ подписки слишком большой или загрузка прервалась.")
}
