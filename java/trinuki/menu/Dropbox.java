package trinuki.menu;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpRetryException;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLDecoder;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.security.SecureRandom;
import java.time.DateTimeException;
import java.time.Instant;
import java.util.ArrayList;
import java.util.Base64;
import java.util.List;
import java.util.Locale;

// The player's own Dropbox, over HTTPS: the app's folder there, and nothing else. Signed in with a code and PKCE, so the
// app holds no secret. No error says a token, a header or what a sign-in answered.
final class Dropbox implements CloudSync.Box {
  static final long LARGEST = 150L << 20; // what one upload takes
  private static final int CONNECT = 10_000, READ = 30_000, LONGEST_WAIT = 30_000;
  private static final long LONGEST_SIGN_IN = 15 * 60_000;
  private static final long EARLY = 5 * 60_000; // a token is renewed this long before it ends

  /** A file in the app's folder. */
  static final class Remote {
    final String name, rev;
    final long modified, size;

    Remote(String name, String rev, long modified, long size) {
      this.name = name;
      this.rev = rev;
      this.modified = modified;
      this.size = size;
    }

    private Remote(JSONObject o) throws JSONException {
      this(o.getString("name"), o.getString("rev"), Instant.parse(o.getString("server_modified")).toEpochMilli(), o.getLong("size"));
    }
  }

  static final class Account {
    String name, email;
    long used, allocated;
  }

  /** The file there is not the one that was to be replaced. */
  static final class Conflict extends IOException {
    Conflict() { super("The saves in the cloud changed meanwhile."); }
  }

  /** The player has to connect again. */
  static final class Disconnected extends IOException {
    private Disconnected() { super("Dropbox no longer accepts this access. Connect again."); }
  }

  static final class Full extends IOException {
    private Full() { super("Your Dropbox is full."); }
  }

  static final class TooLarge extends IOException {
    private TooLarge() { super("These saves are too large for the cloud."); }
  }

  /** Where the account's tokens are kept. */
  interface Tokens {
    String refresh(); // null: no account
    String access();
    long expires();
    void keep(String access, long expires);
  }

  /** What the browser brought back of a sign-in. */
  static final class Return {
    String code;    // for exchange; null: no access
    String problem; // then, what to say; empty: the player said no
  }

  private final String key, api, content;
  private final Tokens tokens;

  Dropbox(String key, Tokens tokens) { this(key, tokens, "https://api.dropboxapi.com", "https://content.dropboxapi.com"); }

  Dropbox(String key, Tokens tokens, String api, String content) {
    this.key = key;
    this.tokens = tokens;
    this.api = api;
    this.content = content;
  }

  /** The same Dropbox, with another account. */
  Dropbox with(Tokens others) { return new Dropbox(key, others, api, content); }

  // ---- signing in

  static String verifier() {
    byte[] b = new byte[48];
    new SecureRandom().nextBytes(b);
    return Base64.getUrlEncoder().withoutPadding().encodeToString(b);
  }

  static String challenge(String verifier) {
    try {
      byte[] sum = MessageDigest.getInstance("SHA-256").digest(verifier.getBytes(StandardCharsets.US_ASCII));
      return Base64.getUrlEncoder().withoutPadding().encodeToString(sum);
    } catch (NoSuchAlgorithmException e) { // every Android has it
      throw new IllegalStateException(e);
    }
  }

  /** The page where the player lets the app in. */
  static String authorizeUrl(String key, String challenge, String state, String redirect) {
    return "https://www.dropbox.com/oauth2/authorize?" + form("client_id", key, "response_type", "code", "code_challenge", challenge,
        "code_challenge_method", "S256", "token_access_type", "offline", "state", state, "redirect_uri", redirect);
  }

  /** The address that page sent the browser to, for the sign-in begun with that state at that time. Any app may send one: null, not ours. */
  static Return returned(String uri, String state, long since, long now) {
    if (uri == null || state == null || state.isEmpty()) return null;
    String code = null, error = null, its = null;
    try {
      for (String field : uri.substring(uri.indexOf('?') + 1).split("&")) {
        int at = field.indexOf('=');
        if (at < 0) continue;
        String value = URLDecoder.decode(field.substring(at + 1), "UTF-8");
        switch (field.substring(0, at)) {
          case "code": code = value; break;
          case "error": error = value; break;
          case "state": its = value; break;
          default: break;
        }
      }
    } catch (IllegalArgumentException | java.io.UnsupportedEncodingException e) {
      return null;
    }
    if (!state.equals(its)) return null;
    Return r = new Return();
    if ("access_denied".equals(error)) r.problem = "";
    else if (now - since > LONGEST_SIGN_IN) r.problem = "The sign-in took too long. Try again.";
    else if (error != null || code == null || code.isEmpty()) r.problem = "Dropbox did not finish the sign-in. Try again.";
    else r.code = code;
    return r;
  }

  /** The code that page gave, for tokens: the lasting one is returned, the other one kept. */
  String exchange(String code, String verifier, String redirect) throws IOException {
    JSONObject o = token(READ, "grant_type", "authorization_code", "code", code, "code_verifier", verifier, "redirect_uri", redirect, "client_id", key);
    try {
      return o.getString("refresh_token");
    } catch (JSONException e) {
      throw strange();
    }
  }

  private JSONObject token(int timeout, String... fields) throws IOException {
    Call c = new Call(api + "/oauth2/token", "application/x-www-form-urlencoded");
    c.body = form(fields).getBytes(StandardCharsets.UTF_8);
    c.timeout = timeout;
    Answer a = c.send(null);
    try {
      if (a.status == 400 && new JSONObject(a.text).optString("error").equals("invalid_grant")) throw new Disconnected();
      if (a.status != 200) throw new IOException("Dropbox did not accept the sign-in (" + a.status + ").");
      JSONObject o = new JSONObject(a.text);
      tokens.keep(o.getString("access_token"), System.currentTimeMillis() + o.getLong("expires_in") * 1000);
      return o;
    } catch (JSONException e) {
      throw strange();
    }
  }

  private synchronized String access(String refused, int timeout) throws IOException {
    String now = tokens.access(), refresh = tokens.refresh();
    if (refresh == null) throw new Disconnected();
    if (now != null && !now.equals(refused) && System.currentTimeMillis() < tokens.expires() - EARLY) return now;
    token(timeout, "grant_type", "refresh_token", "refresh_token", refresh, "client_id", key);
    return tokens.access();
  }

  /** The app's access ends, here and at Dropbox. */
  void revoke() throws IOException { ask("/2/auth/token/revoke", null, READ); }

  // ---- files

  /** null: no such file. */
  Remote metadata(String path, int timeoutMs) throws IOException {
    Answer a = ask("/2/files/get_metadata", object("path", path), timeoutMs);
    return a == null ? null : remote(a.text);
  }

  /** Every file of the app's folder. */
  @Override public List<Remote> list() throws IOException {
    List<Remote> all = new ArrayList<>();
    try {
      Answer a = ask("/2/files/list_folder", object("path", ""), READ);
      while (a != null) {
        JSONObject o = new JSONObject(a.text);
        JSONArray entries = o.getJSONArray("entries");
        for (int i = 0; i < entries.length(); ++i)
          if (entries.getJSONObject(i).getString(".tag").equals("file")) all.add(new Remote(entries.getJSONObject(i)));
        a = o.getBoolean("has_more") ? ask("/2/files/list_folder/continue", object("cursor", o.getString("cursor")), READ) : null;
      }
      return all;
    } catch (JSONException | DateTimeException e) {
      throw strange();
    }
  }

  /** rev: of the file this one replaces; another one there by now, and it is a Conflict. null: there must be none. */
  @Override public Remote upload(String path, File zip, String rev) throws IOException {
    if (zip.length() > LARGEST) throw new TooLarge();
    JSONObject arg = object("path", path, "mode", rev == null ? "add" : object(".tag", "update", "update", rev), "autorename", false,
        "strict_conflict", true, "mute", true);
    Call c = new Call(content + "/2/files/upload", "application/octet-stream");
    c.arg = headerJson(arg);
    c.file = zip;
    Answer a = signed(c);
    if (a == null) throw new Conflict();
    return remote(a.text);
  }

  /** The file, whole or not at all. null: no such file. */
  @Override public Remote download(String path, File to) throws IOException {
    File part = new File(to.getPath() + ".part");
    Call c = new Call(content + "/2/files/download", null);
    c.arg = headerJson(object("path", path));
    c.to = part;
    try {
      Answer a = signed(c);
      if (a == null) return null;
      if (a.result == null) throw strange();
      Remote r = remote(a.result);
      if (part.length() != r.size) throw new IOException("The download stopped half way.");
      if (!part.renameTo(to)) throw new IOException("could not write " + to.getName());
      return r;
    } finally {
      part.delete();
    }
  }

  Account account() throws IOException {
    try {
      Account a = new Account();
      JSONObject who = new JSONObject(ask("/2/users/get_current_account", null, READ).text);
      a.name = who.getJSONObject("name").getString("display_name");
      a.email = who.getString("email");
      JSONObject space = new JSONObject(ask("/2/users/get_space_usage", null, READ).text), share = space.getJSONObject("allocation");
      a.used = share.optLong("used", space.getLong("used")); // a team's, when the space is shared
      a.allocated = share.optLong("allocated");
      return a;
    } catch (JSONException e) {
      throw strange();
    }
  }

  // ---- requests

  private static final class Answer {
    int status;
    String text = "", result; // result: the metadata beside a file
    int wait; // asked to come back after, ms
  }

  private static final class Call {
    final String url, type;
    String arg;
    byte[] body = {};
    File file, to; // sent instead of the body; where a good answer goes
    int timeout = READ;

    Call(String url, String type) {
      this.url = url;
      this.type = type;
    }

    Answer send(String access) throws IOException {
      HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
      try {
        c.setConnectTimeout(Math.min(CONNECT, timeout));
        c.setReadTimeout(timeout);
        c.setInstanceFollowRedirects(false); // no one else gets the token
        c.setUseCaches(false);
        c.setRequestMethod("POST");
        c.setDoOutput(true);
        c.setRequestProperty("Content-Type", type == null ? "application/octet-stream" : type);
        if (access != null) c.setRequestProperty("Authorization", "Bearer " + access);
        if (arg != null) c.setRequestProperty("Dropbox-API-Arg", arg);
        c.setFixedLengthStreamingMode(file == null ? body.length : file.length());
        try (InputStream in = file == null ? new ByteArrayInputStream(body) : new FileInputStream(file); OutputStream out = c.getOutputStream()) {
          copy(in, out);
        }
        Answer a = new Answer();
        try {
          a.status = c.getResponseCode();
        } catch (HttpRetryException e) { // a refused token, as it says it of a body it cannot send again
          a.status = e.responseCode();
          return a;
        }
        a.result = c.getHeaderField("Dropbox-API-Result");
        if (a.status == 429) a.wait = (int) Math.min(LONGEST_WAIT, Math.max(1, c.getHeaderFieldInt("Retry-After", 1)) * 1000L);
        try (InputStream in = a.status >= 400 ? c.getErrorStream() : c.getInputStream()) {
          if (in == null) return a;
          if (a.status == 200 && to != null) {
            try (FileOutputStream out = new FileOutputStream(to)) {
              copy(in, out);
              out.getFD().sync();
            }
          } else {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            copy(in, out);
            a.text = new String(out.toByteArray(), StandardCharsets.UTF_8);
          }
        }
        return a;
      } finally {
        c.disconnect();
      }
    }
  }

  private Answer ask(String path, JSONObject arg, int timeout) throws IOException {
    Call c = new Call(api + path, "application/json");
    c.body = String.valueOf(arg).getBytes(StandardCharsets.UTF_8); // ("null" for a call that takes nothing)
    c.timeout = timeout;
    return signed(c);
  }

  /** The good answer to a call; null: no such file. A refused token is renewed, and a busy server waited for, once. */
  private Answer signed(Call c) throws IOException {
    String access = access(null, c.timeout);
    boolean renewed = false, waited = false;
    for (;;) {
      Answer a = c.send(access);
      if (a.status == 200) return a;
      if (a.status == 401) {
        if (renewed) throw new Disconnected();
        renewed = true;
        access = access(access, c.timeout);
      } else if (a.status == 429 && !waited && a.wait <= c.timeout) {
        waited = true;
        try {
          Thread.sleep(a.wait);
        } catch (InterruptedException e) {
          Thread.currentThread().interrupt();
          throw new IOException("stopped");
        }
      } else if (a.status == 409) {
        String why;
        try {
          why = new JSONObject(a.text).getString("error_summary");
        } catch (JSONException e) {
          throw strange();
        }
        if (why.startsWith("path/not_found")) return null;
        if (why.startsWith("path/conflict")) throw new Conflict();
        if (why.contains("insufficient_space")) throw new Full();
        throw new IOException("Dropbox refused: " + why.replaceAll("[/.]+$", ""));
      } else {
        throw new IOException("Dropbox did not answer as expected (" + a.status + ").");
      }
    }
  }

  private static Remote remote(String json) throws IOException {
    try {
      return new Remote(new JSONObject(json));
    } catch (JSONException | DateTimeException e) {
      throw strange();
    }
  }

  private static IOException strange() { return new IOException("Dropbox did not answer as expected."); }

  /** JSON fit for a header: ASCII alone. */
  static String headerJson(JSONObject o) {
    StringBuilder s = new StringBuilder();
    for (char c : o.toString().toCharArray()) {
      if (c < 0x7f) s.append(c);
      else s.append(String.format(Locale.ROOT, "\\u%04x", (int) c));
    }
    return s.toString();
  }

  private static JSONObject object(Object... namesAndValues) {
    try {
      JSONObject o = new JSONObject();
      for (int i = 0; i < namesAndValues.length; i += 2) o.put((String) namesAndValues[i], namesAndValues[i + 1]);
      return o;
    } catch (JSONException e) { // only for a number that is none
      throw new IllegalArgumentException(e);
    }
  }

  private static String form(String... namesAndValues) {
    StringBuilder s = new StringBuilder();
    try {
      for (int i = 0; i < namesAndValues.length; i += 2)
        s.append(i == 0 ? "" : "&").append(namesAndValues[i]).append('=').append(URLEncoder.encode(namesAndValues[i + 1], "UTF-8"));
    } catch (java.io.UnsupportedEncodingException e) { // every Android has it
      throw new IllegalStateException(e);
    }
    return s.toString();
  }

  private static void copy(InputStream from, OutputStream to) throws IOException {
    byte[] b = new byte[65536];
    for (int n; (n = from.read(b)) > 0;) to.write(b, 0, n);
  }
}
