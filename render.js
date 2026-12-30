// nanotemplate
(function() {
  var _tregex = /(\$\w+)/g;

  String.prototype.template = String.prototype.t = String.prototype.template || function() {
    if (arguments[0] instanceof Array)
      return arguments[0].map(this.t, this).join("");
    else {
      var args = typeof arguments[0] === "object" ? arguments[0] : arguments;
      return this.replace(_tregex, function(match) { return args[match.substr(1)]; });
    }
  };

  if (typeof Element === "function" || typeof Element === "object")
    Element.prototype.template = Element.prototype.t = Element.prototype.template || function() {
      this._tcache = this._tcache || this.innerHTML;
      this.innerHTML = this._tcache.t.apply(this._tcache, arguments);
    };
})();

// main
var objStream = WScript.CreateObject("ADODB.Stream");
var fso = WScript.CreateObject("Scripting.FileSystemObject");
var shell = WScript.CreateObject("Wscript.Shell");
var env = shell.Environment("Process");

function Render(filename, params) {
  objStream.Type = 2;
  objStream.Charset = "utf-8";
  objStream.Open();
  objStream.LoadFromFile(filename + '.template');
  var input = objStream.ReadText();
  objStream.Close();

  var output = input.template(params);
  if (fso.FileExists(filename)) {
    objStream.Type = 2;
    objStream.Charset = "utf-8";
    objStream.Open();
    objStream.LoadFromFile(filename);
    var existing = objStream.ReadText();
    objStream.Close();
    if (existing === output) {
      return false;
    }
  }
  objStream.Type = 2;
  objStream.Charset = "utf-8";
  objStream.Open();
  objStream.WriteText(output);
  objStream.SaveToFile(filename, 2);
  objStream.Close();
  return true;
}

if (WScript.Arguments.length == 0) {
  WScript.Echo("Usage: " + WScript.ScriptName + " <TargetFile> ENV_VAR ...");
  WScript.Quit(1);
}

var filename = WScript.Arguments(0);
var params = {};
var variable;
for (var i = 1; i < WScript.Arguments.length; i++) {
  variable = WScript.Arguments(i);
  params[variable] = env(variable);
  WScript.Echo(variable + "=" + params[variable]);
}
var changed = Render(filename, params);
WScript.Echo((changed ? "Generated " : "Unchanged ") + filename);
