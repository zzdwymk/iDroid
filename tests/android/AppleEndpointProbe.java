// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.probe;

import android.os.Process;
import android.os.SystemClock;
import java.net.Authenticator;
import java.net.CookieHandler;
import java.net.InetAddress;
import java.net.ProtocolException;
import java.net.ResponseCache;
import java.net.URL;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import javax.net.ssl.HttpsURLConnection;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Read-only host transport evidence, not an App Store or Apple ID authentication test. */
public final class AppleEndpointProbe {
    private static final String[] URLS = {
        "https://apps.apple.com/",
        "https://itunes.apple.com/",
        "https://init.itunes.apple.com/bag.xml"
    };
    private static final int SOCKET_TIMEOUT_MS = 5000;
    private static final int DNS_DEADLINE_MS = 5000;
    private static final int HTTPS_DEADLINE_MS = 15000;
    private static final int ERROR_CLASS_LIMIT = 160;

    private AppleEndpointProbe() {}

    private static Object nullable(Object value) {
        return value == null ? JSONObject.NULL : value;
    }

    private static String errorClass(Throwable error) {
        String name = error.getClass().getName();
        return name.substring(0, Math.min(name.length(), ERROR_CLASS_LIMIT));
    }

    private static <T> FutureTask<T> start(Callable<T> work, String name) {
        FutureTask<T> task = new FutureTask<T>(work);
        Thread worker = new Thread(task, name);
        // InetAddress/native I/O need not honor interruption. main exits its private VM.
        worker.setDaemon(true);
        worker.start();
        return task;
    }

    private static JSONObject dns(final String host) throws JSONException {
        long started = SystemClock.elapsedRealtime();
        JSONArray addresses = new JSONArray();
        String outcome = "ok";
        Throwable error = null;
        FutureTask<InetAddress[]> task = start(new Callable<InetAddress[]>() {
            @Override public InetAddress[] call() throws Exception {
                return InetAddress.getAllByName(host);
            }
        }, "apple-probe-dns");
        try {
            InetAddress[] resolved = task.get(DNS_DEADLINE_MS, TimeUnit.MILLISECONDS);
            if (resolved.length == 0) {
                throw new java.net.UnknownHostException();
            }
            for (InetAddress address : resolved) {
                // Numeric only: getHostName() could trigger reverse DNS.
                addresses.put(address.getHostAddress());
            }
        } catch (TimeoutException failure) {
            outcome = "timeout";
            error = failure;
            task.cancel(true);
        } catch (ExecutionException failure) {
            outcome = "error";
            error = failure.getCause();
        } catch (Exception failure) {
            outcome = "error";
            error = failure;
            task.cancel(true);
            if (failure instanceof InterruptedException) Thread.currentThread().interrupt();
        }
        return new JSONObject()
            .put("outcome", outcome)
            .put("elapsedMs", SystemClock.elapsedRealtime() - started)
            .put("deadlineMs", DNS_DEADLINE_MS)
            .put("addresses", addresses)
            .put("errorClass", error == null ? JSONObject.NULL : errorClass(error));
    }

    /** Only the worker writes measurements; a timeout freezes them before serialization. */
    private static final class HttpsState {
        private final long started = SystemClock.elapsedRealtime();
        private long phaseStarted = started;
        private String phase = "connect_tls";
        private Long connectTlsMs;
        private Long responseHeadersMs;
        private Long elapsedMs;
        private String cipherSuite;
        private Integer status;
        private String outcome = "pending";
        private String failureClass;
        private String failedStage;
        private boolean finished;

        synchronized void connected(String cipher) {
            if (finished) return;
            long now = SystemClock.elapsedRealtime();
            connectTlsMs = now - phaseStarted;
            cipherSuite = cipher;
            phaseStarted = now;
            phase = "response_headers";
        }

        synchronized void response(int code) {
            if (finished) return;
            long now = SystemClock.elapsedRealtime();
            responseHeadersMs = now - phaseStarted;
            elapsedMs = now - started;
            status = code;
            outcome = "response";
            finished = true;
        }

        synchronized void fail(Throwable error, String result) {
            if (finished) return;
            long now = SystemClock.elapsedRealtime();
            if ("connect_tls".equals(phase)) connectTlsMs = now - phaseStarted;
            else responseHeadersMs = now - phaseStarted;
            elapsedMs = now - started;
            failedStage = phase;
            failureClass = errorClass(error);
            outcome = result;
            finished = true;
        }

        synchronized JSONObject json() throws JSONException {
            return new JSONObject()
                .put("outcome", outcome)
                .put("method", "HEAD")
                .put("connectTimeoutMs", SOCKET_TIMEOUT_MS)
                .put("readTimeoutMs", SOCKET_TIMEOUT_MS)
                .put("deadlineMs", HTTPS_DEADLINE_MS)
                .put("connectTlsMs", nullable(connectTlsMs))
                .put("responseHeadersMs", nullable(responseHeadersMs))
                .put("elapsedMs", nullable(elapsedMs))
                .put("tls", new JSONObject()
                    .put("cipherSuite", nullable(cipherSuite))
                    // Android's public HttpsURLConnection has no TLS version accessor.
                    .put("protocol", JSONObject.NULL)
                    .put("defaultTrustAndHostnameVerification", true)
                    .put("handshakeObserved", cipherSuite != null))
                .put("httpStatus", nullable(status))
                .put("httpResponseObserved", status != null)
                .put("statusMeaning", "host_transport_only_not_appstore_or_auth")
                .put("failedStage", nullable(failedStage))
                .put("errorClass", nullable(failureClass));
        }
    }

    private static JSONObject https(final URL url) throws JSONException {
        final HttpsState state = new HttpsState();
        FutureTask<Void> task = start(new Callable<Void>() {
            @Override public Void call() {
                HttpsURLConnection connection = null;
                try {
                    // Keep Android's resolver/proxy/TLS policy, never a trust-all verifier.
                    connection = (HttpsURLConnection) url.openConnection();
                    connection.setRequestMethod("HEAD");
                    connection.setInstanceFollowRedirects(false);
                    connection.setConnectTimeout(SOCKET_TIMEOUT_MS);
                    connection.setReadTimeout(SOCKET_TIMEOUT_MS);
                    connection.setUseCaches(false);
                    connection.setDoOutput(false);
                    connection.setRequestProperty("Cache-Control", "no-store, no-cache");
                    connection.setRequestProperty("Pragma", "no-cache");
                    connection.setRequestProperty("User-Agent", "iDroid-AppleEndpointProbe/1");
                    connection.connect();
                    state.connected(connection.getCipherSuite());
                    int status = connection.getResponseCode();
                    if (status < 200 || status > 599) throw new ProtocolException();
                    state.response(status);
                    // Never getInputStream(), getErrorStream(), or inspect a response body.
                } catch (Exception failure) {
                    state.fail(failure, "error");
                } finally {
                    if (connection != null) {
                        try { connection.disconnect(); } catch (RuntimeException ignored) {}
                    }
                }
                return null;
            }
        }, "apple-probe-https");
        try {
            task.get(HTTPS_DEADLINE_MS, TimeUnit.MILLISECONDS);
        } catch (TimeoutException failure) {
            state.fail(failure, "timeout");
            task.cancel(true);
        } catch (ExecutionException failure) {
            state.fail(failure.getCause(), "error");
        } catch (InterruptedException failure) {
            state.fail(failure, "error");
            task.cancel(true);
            Thread.currentThread().interrupt();
        }
        return state.json();
    }

    private static JSONObject base(int uid) throws JSONException {
        return new JSONObject()
            .put("schema", "dev.idroid.apple_endpoint_probe.v1")
            .put("scope", "android_host_transport_only")
            .put("uid", uid)
            .put("expectedUid", JSONObject.NULL)
            .put("uidMatchesExpected", JSONObject.NULL)
            .put("endpoints", new JSONArray())
            .put("policy", new JSONObject()
                .put("accountsAccessed", false)
                .put("authorizationEnabled", false)
                .put("cookiesEnabled", false)
                .put("redirectsFollowed", false)
                .put("responseBodyRead", false)
                .put("cacheEnabled", false)
                .put("systemNetworkSettingsChanged", false))
            .put("appStoreAuthenticated", false)
            .put("appStoreUsabilityVerified", false);
    }

    private static void emit(JSONObject report, int exitCode) throws JSONException {
        report.put("exitCode", exitCode);
        System.out.println(report.toString());
        System.out.flush();
        // Required to bound native DNS workers in this standalone app_process VM.
        System.exit(exitCode);
    }

    public static void main(String[] args) {
        JSONObject report = null;
        long started = SystemClock.elapsedRealtime();
        try {
            int uid = Process.myUid();
            report = base(uid);
            int expected;
            try {
                if (args.length != 2 || !"--expected-uid".equals(args[0])) {
                    throw new IllegalArgumentException();
                }
                expected = Integer.parseInt(args[1]);
                // Do not accept root/shell/system identities as an app UID target.
                if (expected < Process.FIRST_APPLICATION_UID) throw new IllegalArgumentException();
            } catch (IllegalArgumentException invalid) {
                report.put("errorClass", errorClass(invalid));
                report.put("outcome", "invalid_arguments_no_network");
                emit(report, 3);
                return;
            }
            report.put("expectedUid", expected).put("uidMatchesExpected", uid == expected);
            if (uid != expected) {
                report.put("errorClass", "java.lang.SecurityException");
                report.put("outcome", "uid_mismatch_no_network");
                emit(report, 3);
                return;
            }
            // These defaults belong only to this new VM, not the live app or Android settings.
            // Android has no public Authenticator.getDefault()/per-connection authenticator.
            // Clearing it prevents automatic origin/proxy authentication on 401/407.
            Authenticator.setDefault(null);
            CookieHandler.setDefault(null);
            ResponseCache.setDefault(null);

            JSONArray endpoints = new JSONArray();
            boolean allDnsAndHostResponses = true;
            for (String fixedUrl : URLS) {
                URL url = new URL(fixedUrl);
                JSONObject dnsResult = dns(url.getHost());
                // Independent probe: DNS failure does not suppress the HTTPS attempt.
                JSONObject httpsResult = https(url);
                endpoints.put(new JSONObject()
                    .put("url", fixedUrl)
                    .put("host", url.getHost())
                    .put("dns", dnsResult)
                    .put("https", httpsResult));
                allDnsAndHostResponses &= "ok".equals(dnsResult.getString("outcome"))
                    && httpsResult.getBoolean("httpResponseObserved");
            }
            report.put("endpoints", endpoints)
                .put("elapsedMs", SystemClock.elapsedRealtime() - started)
                .put("allDnsAndHostResponsesObserved", allDnsAndHostResponses)
                .put("outcome", allDnsAndHostResponses
                    ? "host_transport_observed_not_appstore_success" : "incomplete_host_transport");
            emit(report, allDnsAndHostResponses ? 0 : 2);
        } catch (Exception failure) {
            try {
                if (report == null) report = base(Process.myUid());
                report.put("outcome", "probe_error")
                    .put("errorClass", errorClass(failure))
                    .put("elapsedMs", SystemClock.elapsedRealtime() - started);
                emit(report, 3);
            } catch (Exception cannotSerialize) {
                // This literal fallback still has typed UID/error data, never an error message.
                System.out.println("{\"schema\":\"dev.idroid.apple_endpoint_probe.v1\",\"uid\":"
                    + Process.myUid() + ",\"outcome\":\"serialization_error\",\"exitCode\":3}");
                System.out.flush();
                System.exit(3);
            }
        }
    }
}
