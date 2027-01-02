package trinuki.menu;

import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;

import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.List;

// Dropbox's answers come from a server of this test, in the shapes of its published specification.
final class DropboxTest {
  private static final String ACCESS = "sl.the-access-token", FRESH = "sl.the-fresh-token", REFRESH = "the-refresh-token", KEY = "appkey";
  private static final String FILE = "{\".tag\":\"file\",\"name\":\"Game [t1].zip\",\"path_display\":\"/Game [t1].zip\",\"rev\":\"a1c10ce0dd78\",\"size\":5,"
      + "\"server_modified\":\"2027-01-01T14:10:00Z\",\"client_modified\":\"2026-12-31T00:00:00Z\"}";

  private static final class Request {
    String path, body, arg, type, authorization;
  }

  private static final class Answer {
    int status, cut; // cut: bytes promised and never sent
    String body;
    String[] headers;
  }

  private static final class Kept implements Dropbox.Tokens {
    String refresh = REFRESH, access = ACCESS;
    long expires = System.currentTimeMillis() + 3600_000;

    @Override public String refresh() { return refresh; }
    @Override public String access() { return access; }
    @Override public long expires() { return expires; }
    @Override public void keep(String access, long expires) {
      this.access = access;
      this.expires = expires;
    }
  }

  private static final List<Request> asked = new ArrayList<>();
  private static final Deque<Answer> answers = new ArrayDeque<>();
  private static Kept tokens;
  private static Dropbox box;
  private static File temp;

  public static void main(String[] args) throws Exception {
    temp = Files.createTempDirectory("dropbox").toFile();
    HttpServer server = HttpServer.create(new InetSocketAddress(InetAddress.getLoopbackAddress(), 0), 0);
    server.createContext("/", DropboxTest::handle);
    server.start();
    String host = "http://127.0.0.1:" + server.getAddress().getPort();
    try {
      for (Test t : new Test[] {DropboxTest::signInPieces, DropboxTest::backFromTheBrowser, DropboxTest::codeBecomesTokens, DropboxTest::metadata, DropboxTest::upload, DropboxTest::uploadRefused,
          DropboxTest::uploadTooLarge, DropboxTest::download, DropboxTest::downloadCutShort, DropboxTest::tokenAboutToExpire, DropboxTest::tokenRefused,
          DropboxTest::accessRevoked, DropboxTest::busy, DropboxTest::list, DropboxTest::account, DropboxTest::revoke, DropboxTest::strangeAnswers}) {
        asked.clear();
        answers.clear();
        tokens = new Kept();
        box = new Dropbox(KEY, tokens, host + "/api", host + "/content");
        t.run();
        assert answers.isEmpty() : "answers not asked for: " + answers.size();
        for (Request r : asked) assert !(r.body + r.arg).contains("client_secret");
      }
    } finally {
      server.stop(0);
      SaveFiles.erase(temp);
    }
  }

  private static void signInPieces() {
    // the example of RFC 7636
    assert Dropbox.challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk").equals("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
    assert Dropbox.verifier().matches("[A-Za-z0-9_-]{64}") && !Dropbox.verifier().equals(Dropbox.verifier());
    assert Dropbox.authorizeUrl(KEY, "ch", "st", "db-appkey://2/token").equals("https://www.dropbox.com/oauth2/authorize?client_id=appkey&response_type=code"
        + "&code_challenge=ch&code_challenge_method=S256&token_access_type=offline&state=st&redirect_uri=db-appkey%3A%2F%2F2%2Ftoken");
    String header = Dropbox.headerJson(new JSONObject().put("path", "/é日\u007f"));
    assert header.contains("\\u00e9\\u65e5\\u007f") && header.chars().allMatch(c -> c < 0x7f) : header;
    assert new JSONObject(header).getString("path").equals("/é日\u007f");
  }

  private static void backFromTheBrowser() {
    String back = "db-appkey://2/token?";
    Dropbox.Return r = Dropbox.returned(back + "code=a%2Bb&state=st", "st", 1000, 2000);
    assert r.code.equals("a+b") && r.problem == null;
    // the player said no, and took too long
    r = Dropbox.returned(back + "error=access_denied&error_description=The+user+chose+not+to&state=st", "st", 1000, 2000);
    assert r.code == null && r.problem.isEmpty() : "no is no failure";
    r = Dropbox.returned(back + "error=server_error&state=st", "st", 1000, 2000);
    assert r.code == null && !r.problem.isEmpty();
    r = Dropbox.returned(back + "code=x&state=st", "st", 1000, 1001 + 15 * 60_000);
    assert r.code == null && !r.problem.isEmpty();
    r = Dropbox.returned(back + "state=st", "st", 1000, 2000);
    assert r.code == null && !r.problem.isEmpty();
    // not an answer to what this app asked: as if it never came
    for (String uri : new String[] {null, "", "db-appkey://2/token", back + "code=x", back + "code=x&state=", back + "code=x&state=other", back + "code=x&state=%", back + "error=access_denied"})
      assert Dropbox.returned(uri, "st", 1000, 2000) == null : uri;
    assert Dropbox.returned(back + "code=x&state=null", null, 0, 2000) == null : "nothing was asked";
    assert Dropbox.returned(back + "code=x&state=", "", 0, 2000) == null;
  }

  private static void codeBecomesTokens() throws IOException {
    tokens.access = null;
    answer(200, "{\"access_token\":\"" + FRESH + "\",\"expires_in\":14400,\"refresh_token\":\"" + REFRESH + "\",\"token_type\":\"bearer\"}");
    assert box.exchange("the code", "ver", "db-appkey://2/token").equals(REFRESH);
    assert tokens.access.equals(FRESH) && Math.abs(tokens.expires - System.currentTimeMillis() - 14400_000) < 60_000;
    assert asked.get(0).path.equals("/api/oauth2/token") && asked.get(0).type.startsWith("application/x-www-form-urlencoded") && asked.get(0).authorization == null;
    assert asked.get(0).body.equals("grant_type=authorization_code&code=the+code&code_verifier=ver&redirect_uri=db-appkey%3A%2F%2F2%2Ftoken&client_id=appkey") : asked.get(0).body;
    answer(400, "{\"error\":\"invalid_grant\",\"error_description\":\"code the code is old\"}");
    IOException e = fails(IOException.class, () -> box.exchange("the code", "ver", "r"));
    assert !e.getMessage().contains("the code") : e.getMessage();
  }

  private static void metadata() throws IOException {
    answer(200, FILE);
    Dropbox.Remote r = box.metadata("/Game [t1].zip", 4000);
    assert r.rev.equals("a1c10ce0dd78") && r.size == 5 && r.modified == 1798812600000L && r.name.equals("Game [t1].zip") : r.modified;
    Request q = asked.get(0);
    assert q.path.equals("/api/2/files/get_metadata") && q.type.equals("application/json") && q.authorization.equals("Bearer " + ACCESS);
    assert new JSONObject(q.body).getString("path").equals("/Game [t1].zip");
    answer(409, "{\"error_summary\":\"path/not_found/..\",\"error\":{\".tag\":\"path\",\"path\":{\".tag\":\"not_found\"}}}");
    assert box.metadata("/x.zip", 4000) == null;
    answer(409, "{\"error_summary\":\"path/restricted_content/.\",\"error\":{}}");
    fails(IOException.class, () -> box.metadata("/x.zip", 4000));
  }

  private static void upload() throws IOException {
    answer(200, FILE);
    assert box.upload("/é.zip", file("hello"), "015f9a").rev.equals("a1c10ce0dd78");
    Request q = asked.get(0);
    assert q.path.equals("/content/2/files/upload") && q.type.equals("application/octet-stream") && q.body.equals("hello");
    JSONObject arg = new JSONObject(q.arg);
    assert arg.getString("path").equals("/é.zip") && arg.getBoolean("strict_conflict") && !arg.getBoolean("autorename") && arg.getBoolean("mute");
    assert arg.getJSONObject("mode").getString(".tag").equals("update") && arg.getJSONObject("mode").getString("update").equals("015f9a");
    answer(200, FILE);
    box.upload("/new.zip", file("hello"), null);
    assert new JSONObject(asked.get(1).arg).getString("mode").equals("add") : "a file nobody knew of is never written over";
  }

  private static void uploadRefused() throws IOException {
    File zip = file("hello");
    answer(409, "{\"error_summary\":\"path/conflict/file/...\",\"error\":{}}");
    fails(Dropbox.Conflict.class, () -> box.upload("/x.zip", zip, "015f9a"));
    answer(409, "{\"error_summary\":\"path/not_found/\",\"error\":{}}"); // the one to replace is gone
    fails(Dropbox.Conflict.class, () -> box.upload("/x.zip", zip, "015f9a"));
    for (String why : new String[] {"insufficient_space", "team_folder_insufficient_space", "member_folder_insufficient_space"}) {
      answer(409, "{\"error_summary\":\"path/" + why + "/..\",\"error\":{}}");
      fails(Dropbox.Full.class, () -> box.upload("/x.zip", zip, "015f9a"));
    }
  }

  private static void uploadTooLarge() throws IOException {
    File big = new File(temp, "big");
    try (RandomAccessFile f = new RandomAccessFile(big, "rw")) {
      f.setLength(150L * 1024 * 1024 + 1);
    }
    fails(Dropbox.TooLarge.class, () -> box.upload("/x.zip", big, null));
    assert asked.isEmpty();
  }

  private static void download() throws IOException {
    File to = new File(temp, "got.zip");
    answer(200, "hello", "Dropbox-API-Result", FILE);
    assert box.download("/é.zip", to).rev.equals("a1c10ce0dd78");
    assert SaveFiles.text(to).equals("hello");
    assert asked.get(0).path.equals("/content/2/files/download") && new JSONObject(asked.get(0).arg).getString("path").equals("/é.zip");
    answer(409, "{\"error_summary\":\"path/not_found/\",\"error\":{}}");
    assert box.download("/gone.zip", new File(temp, "gone.zip")) == null;
    assert !new File(temp, "gone.zip").exists();
  }

  private static void downloadCutShort() throws IOException {
    File to = new File(temp, "cut.zip");
    answer(200, "hel", "Dropbox-API-Result", FILE);
    fails(IOException.class, () -> box.download("/x.zip", to));
    answer(200, "hel", "Dropbox-API-Result", FILE);
    answers.getLast().cut = 2;
    fails(IOException.class, () -> box.download("/x.zip", to));
    assert !to.exists() && !new File(temp, "cut.zip.part").exists();
  }

  private static void tokenAboutToExpire() throws IOException {
    tokens.expires = System.currentTimeMillis() + 4 * 60_000;
    answer(200, "{\"access_token\":\"" + FRESH + "\",\"expires_in\":14400}");
    answer(200, FILE);
    box.metadata("/x.zip", 4000);
    assert asked.get(0).path.equals("/api/oauth2/token") && asked.get(0).body.equals("grant_type=refresh_token&refresh_token=" + REFRESH + "&client_id=appkey");
    assert asked.get(1).authorization.equals("Bearer " + FRESH);
  }

  private static void tokenRefused() throws IOException {
    // an upload too: its body is sent from the start again
    answer(401, "{\"error_summary\":\"expired_access_token/\",\"error\":{}}");
    answer(200, "{\"access_token\":\"" + FRESH + "\",\"expires_in\":14400}");
    answer(200, FILE);
    box.upload("/x.zip", file("hello"), null);
    assert asked.size() == 3 && asked.get(2).body.equals("hello") && asked.get(2).authorization.equals("Bearer " + FRESH);
  }

  private static void accessRevoked() throws IOException {
    answer(401, "{\"error_summary\":\"invalid_access_token/\",\"error\":{}}");
    answer(400, "{\"error\":\"invalid_grant\",\"error_description\":\"" + REFRESH + "\"}");
    fails(Dropbox.Disconnected.class, () -> box.metadata("/x.zip", 4000));
    assert asked.size() == 2;
    answer(401, "{}"); // refused even with a token just made
    answer(200, "{\"access_token\":\"" + FRESH + "\",\"expires_in\":14400}");
    answer(401, "{}");
    fails(Dropbox.Disconnected.class, () -> box.metadata("/x.zip", 4000));
    tokens.refresh = null;
    tokens.access = null;
    fails(Dropbox.Disconnected.class, () -> box.metadata("/x.zip", 4000));
    assert asked.size() == 5 : "nothing to ask without an account";
  }

  private static void busy() throws IOException {
    answer(429, "{}", "Retry-After", "1");
    answer(200, FILE);
    long start = System.nanoTime();
    box.metadata("/x.zip", 4000);
    assert System.nanoTime() - start > 900_000_000L;
    answer(429, "{}", "Retry-After", "1");
    answer(429, "{}", "Retry-After", "1");
    fails(IOException.class, () -> box.metadata("/x.zip", 4000)); // once again, not for ever
    answer(429, "{}", "Retry-After", "20");
    start = System.nanoTime();
    fails(IOException.class, () -> box.metadata("/x.zip", 4000)); // longer than the caller can wait
    assert System.nanoTime() - start < 3_000_000_000L;
  }

  private static void list() throws IOException {
    answer(200, "{\"entries\":[" + FILE + ",{\".tag\":\"folder\",\"name\":\"mine\"}],\"cursor\":\"c1\",\"has_more\":true}");
    answer(200, "{\"entries\":[" + FILE.replace("[t1]", "[t2]") + "],\"cursor\":\"c2\",\"has_more\":false}");
    List<Dropbox.Remote> all = box.list();
    assert all.size() == 2 && all.get(1).name.equals("Game [t2].zip");
    assert asked.get(0).path.equals("/api/2/files/list_folder") && new JSONObject(asked.get(0).body).getString("path").isEmpty();
    assert asked.get(1).path.equals("/api/2/files/list_folder/continue") && new JSONObject(asked.get(1).body).getString("cursor").equals("c1");
  }

  private static void account() throws IOException {
    String who = "{\"name\":{\"display_name\":\"Nina Example\"},\"email\":\"nina@example.com\"}";
    answer(200, who);
    answer(200, "{\"used\":620,\"allocation\":{\".tag\":\"individual\",\"allocated\":2000}}");
    Dropbox.Account a = box.account();
    assert a.name.equals("Nina Example") && a.email.equals("nina@example.com") && a.used == 620 && a.allocated == 2000;
    assert asked.get(0).path.equals("/api/2/users/get_current_account") && asked.get(1).path.equals("/api/2/users/get_space_usage");
    assert asked.get(0).body.equals("null") && asked.get(0).type.equals("application/json");
    answer(200, who);
    answer(200, "{\"used\":5,\"allocation\":{\".tag\":\"team\",\"used\":900,\"allocated\":1000}}");
    a = box.account();
    assert a.used == 900 && a.allocated == 1000 : "a team's space is filled by everyone in it";
  }

  private static void revoke() throws IOException {
    answer(200, "null");
    box.revoke();
    assert asked.get(0).path.equals("/api/2/auth/token/revoke") && asked.get(0).authorization.equals("Bearer " + ACCESS);
  }

  private static void strangeAnswers() {
    answer(200, "<html>a network's sign-in page</html>");
    fails(IOException.class, () -> box.metadata("/x.zip", 4000));
    answer(200, "{}");
    fails(IOException.class, () -> box.metadata("/x.zip", 4000));
    answer(302, "", "Location", "/elsewhere");
    fails(IOException.class, () -> box.metadata("/x.zip", 4000));
    assert asked.stream().noneMatch(r -> r.path.equals("/elsewhere")) : "the token follows nobody";
    answer(500, "oops");
    fails(IOException.class, () -> box.metadata("/x.zip", 4000));
    answer(200, "hello"); // no metadata beside the file
    fails(IOException.class, () -> box.download("/x.zip", new File(temp, "strange.zip")));
    assert !new File(temp, "strange.zip").exists();
  }

  // ---- helpers

  private interface Test { void run() throws IOException; }

  private static <E extends IOException> E fails(Class<E> how, Test t) {
    try {
      t.run();
    } catch (IOException e) {
      assert how.isInstance(e) : e;
      for (Throwable c = e; c != null; c = c.getCause())
        for (String secret : new String[] {ACCESS, FRESH, REFRESH}) assert !String.valueOf(c.getMessage()).contains(secret) : "a token in an error";
      return how.cast(e);
    }
    throw new AssertionError("no " + how.getSimpleName());
  }

  private static void answer(int status, String body, String... headers) {
    Answer a = new Answer();
    a.status = status;
    a.body = body;
    a.headers = headers;
    answers.add(a);
  }

  private static File file(String text) throws IOException { return Files.write(new File(temp, "up.zip").toPath(), text.getBytes(StandardCharsets.UTF_8)).toFile(); }

  private static void handle(HttpExchange x) throws IOException {
    Request r = new Request();
    r.path = x.getRequestURI().getPath();
    r.body = new String(x.getRequestBody().readAllBytes(), StandardCharsets.UTF_8);
    r.arg = x.getRequestHeaders().getFirst("Dropbox-API-Arg");
    r.type = x.getRequestHeaders().getFirst("Content-Type");
    r.authorization = x.getRequestHeaders().getFirst("Authorization");
    asked.add(r);
    Answer a = answers.poll();
    if (a == null) a = new Answer();
    byte[] body = a.body == null ? new byte[0] : a.body.getBytes(StandardCharsets.UTF_8);
    for (int i = 0; a.headers != null && i < a.headers.length; i += 2) x.getResponseHeaders().set(a.headers[i], a.headers[i + 1]);
    x.sendResponseHeaders(a.status == 0 ? 599 : a.status, body.length + a.cut == 0 ? -1 : body.length + a.cut);
    if (body.length > 0) x.getResponseBody().write(body);
    x.close();
  }
}
