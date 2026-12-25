using Playnite.SDK.Data;

namespace SunshineLaunch
{
    /// <summary>A line from a client of the pipe.</summary>
    public class Request
    {
        [SerializationPropertyName("type")]
        public string Type { get; set; }

        [SerializationPropertyName("game")]
        public string Game { get; set; }
    }
}
