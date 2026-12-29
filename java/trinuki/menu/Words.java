package trinuki.menu;

import android.content.Context;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// The app's texts in the phone's language: the code has them in English, words/<language>.txt what each is in another,
// put in as they are shown. What is not there (a game's title, a log's line) is shown as it is.
final class Words {
  private static final class Rule {
    final Pattern said;
    final String as;

    Rule(String said, String as) {
      StringBuilder p = new StringBuilder();
      for (String part : said.split("(?<=[#*])|(?=[#*])")) p.append(part.equals("#") ? "([0-9][0-9.]*(?: [KMG]?B)?)" : part.equals("*") ? "(.*)" : Pattern.quote(part));
      this.said = Pattern.compile(p.toString(), Pattern.DOTALL);
      this.as = as;
    }

    String of(String s) {
      Matcher m = said.matcher(s);
      if (!m.matches()) return null;
      StringBuilder out = new StringBuilder();
      int n = 0;
      for (char c : as.toCharArray())
        if ((c == '#' || c == '*') && n < m.groupCount()) out.append(m.group(++n));
        else out.append(c);
      return out.toString();
    }
  }

  private static final String BETWEEN = "  ·  ";
  private static final int KEPT = 512;
  private static final List<Rule> RULES = new ArrayList<>();
  private static final Map<String, String> KNOWN = new HashMap<>(), ASKED = new HashMap<>(); // ASKED: those said lately, each drawn at every picture
  private static String language = "";

  /** The language's words, read once; each screen of the app calls it first. */
  static synchronized void begin(Context c) {
    String now = Locale.getDefault().getLanguage();
    if (now.equals(language)) return;
    language = now;
    KNOWN.clear();
    ASKED.clear();
    RULES.clear();
    try (InputStream in = c.getAssets().open("words/" + now + ".txt")) {
      ByteArrayOutputStream all = new ByteArrayOutputStream();
      byte[] b = new byte[8192];
      for (int n; (n = in.read(b)) > 0;) all.write(b, 0, n);
      for (String line : new String(all.toByteArray(), StandardCharsets.UTF_8).split("\n")) {
        int same = line.indexOf(" = ");
        if (same < 0 || line.startsWith("# --") || line.startsWith("# The ") || line.startsWith("# Another ")) continue;
        String said = line.substring(0, same), as = line.substring(same + 3);
        if (said.indexOf('#') >= 0 || said.indexOf('*') >= 0) RULES.add(new Rule(said, as));
        else KNOWN.put(said, as);
      }
    } catch (IOException e) {
      // no words in it: English
    }
  }

  static synchronized String of(String s) {
    if (KNOWN.isEmpty() || s == null || s.isEmpty()) return s;
    String as = ASKED.get(s);
    if (as != null) return as;
    if (ASKED.size() >= KEPT) ASKED.clear();
    ASKED.put(s, as = found(s));
    return as;
  }

  private static String found(String s) {
    String as = KNOWN.get(s);
    if (as != null) return as;
    for (Rule r : RULES) if ((as = r.of(s)) != null) return as;
    if (!s.contains(BETWEEN)) return s;
    StringBuilder out = new StringBuilder();
    for (String part : s.split(BETWEEN, -1)) out.append(out.length() == 0 ? "" : BETWEEN).append(found(part));
    return out.toString();
  }

  /** An item as the screen reader says it: its name, then its value or what is under it. */
  static String aloud(String s) {
    String as = of(s);
    if (!as.equals(s)) return as;
    int two = s.indexOf(": "), dot = s.indexOf(". ");
    int at = two < 0 ? dot : dot < 0 ? two : Math.min(two, dot);
    if (s.startsWith("Small screen: ") || s.startsWith("Touch controls: ")) at = s.lastIndexOf(": ");
    return at < 0 ? s : of(s.substring(0, at)) + s.substring(at, at + 2) + of(s.substring(at + 2));
  }

  /** For dates: the words' own. */
  static synchronized Locale locale() { return KNOWN.isEmpty() ? Locale.ENGLISH : Locale.getDefault(); }

  private Words() {}
}
